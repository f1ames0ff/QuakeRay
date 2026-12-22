/*
Copyright (C) 2022 Axel Gneiting

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// tasks.c -- parallel task system

#include "tasks.h"
#include "atomics.h"
#include "quakedef.h"

#if defined(USE_HELGRIND)
#include "valgrind/helgrind.h"
#else
#define ANNOTATE_HAPPENS_BEFORE(x) \
	do                             \
	{                              \
	} while (false)
#define ANNOTATE_HAPPENS_AFTER(x) \
	do                            \
	{                             \
	} while (false)
#define ANNOTATE_HAPPENS_BEFORE_FORGET_ALL(x) \
	do                                        \
	{                                         \
	} while (false)
#endif

#define NUM_INDEX_BITS       9u
#define MAX_PENDING_TASKS    (1u << NUM_INDEX_BITS)
#define MAX_DEPENDENT_TASKS  64
#define MAX_PAYLOAD_SIZE     64
#define MAX_WORKERS          MAX_TASK_WORKERS
#define MAX_EXECUTABLE_TASKS (MAX_PENDING_TASKS * MAX_WORKERS)
#define WAIT_SPIN_COUNT      100
#define TASK_INDEX_SHUTDOWN  0xFFFFFFFEu
#define NUM_EPOCH_BITS       (64u - NUM_INDEX_BITS)
#define EPOCH_MASK           ((1ULL << NUM_EPOCH_BITS) - 1ULL)
#define EPOCH_WRAP           (EPOCH_MASK - 1ULL)

COMPILE_TIME_ASSERT (tasks_exec_cap, MAX_EXECUTABLE_TASKS >= MAX_PENDING_TASKS * MAX_WORKERS);
COMPILE_TIME_ASSERT (tasks_pending_min, MAX_PENDING_TASKS >= 512);
COMPILE_TIME_ASSERT (tasks_index_bits_match, MAX_PENDING_TASKS == (1u << NUM_INDEX_BITS));
COMPILE_TIME_ASSERT (
	tasks_handle_never_invalid,
	((uint64_t)(MAX_PENDING_TASKS - 1u) | (EPOCH_WRAP << NUM_INDEX_BITS)) != INVALID_TASK_HANDLE);

typedef enum
{
	TASK_TYPE_NONE,
	TASK_TYPE_SCALAR,
	TASK_TYPE_INDEXED,
} task_type_t;

typedef struct
{
	task_type_t     task_type;
	int             num_dependents;
	int             indexed_limit;
	atomic_uint32_t remaining_workers;
	atomic_uint32_t remaining_dependencies;
	atomic_uint32_t user_submitted;
	uint64_t        epoch;
	void           *func;
	const char     *debug_name;
	SDL_mutex      *epoch_mutex;
	SDL_cond       *epoch_condition;
	uint8_t         payload[MAX_PAYLOAD_SIZE];
	task_handle_t   dependent_task_handles[MAX_DEPENDENT_TASKS];
} task_t;

typedef struct
{
	uint32_t        capacity_mask;
	atomic_uint64_t state;
	SDL_sem        *push_semaphore;
	SDL_sem        *pop_semaphore;
	atomic_uint32_t task_indices[1];
} task_queue_t;

typedef struct
{
	atomic_uint32_t index;
	uint32_t        limit;
} task_counter_t;

static qboolean             tasks_initialized = false;
static int                  num_workers = 0;
static uint32_t             tasks_watchdog_timeout_ms = 5000u;
static task_t               tasks[MAX_PENDING_TASKS];
static task_queue_t        *free_task_queue = NULL;
static task_queue_t        *executable_task_queue = NULL;
static task_counter_t      *indexed_task_counters = NULL;
static SDL_Thread          *worker_threads[MAX_WORKERS];
static uint8_t              steal_worker_indices[MAX_WORKERS * 2];
static THREAD_LOCAL qboolean is_worker = false;
static THREAD_LOCAL int      current_worker_index = -1;

/*
====================
IndexedTaskCounterIndex
====================
*/
static inline int IndexedTaskCounterIndex (uint32_t task_index, int worker_index)
{
	return ((int)MAX_PENDING_TASKS * worker_index) + (int)task_index;
}

/*
====================
IndexFromTaskHandle
====================
*/
static inline uint32_t IndexFromTaskHandle (task_handle_t handle)
{
	return (uint32_t)(handle & (uint64_t)(MAX_PENDING_TASKS - 1u));
}

/*
====================
EpochFromTaskHandle
====================
*/
static inline uint64_t EpochFromTaskHandle (task_handle_t handle)
{
	return (handle >> NUM_INDEX_BITS) & EPOCH_MASK;
}

/*
====================
CreateTaskHandle
====================
*/
static inline task_handle_t CreateTaskHandle (uint32_t index, uint64_t epoch)
{
	return (task_handle_t)(index & (MAX_PENDING_TASKS - 1u)) | ((epoch & EPOCH_MASK) << NUM_INDEX_BITS);
}

/*
====================
SpinWaitSemaphore
====================
*/
static inline void SpinWaitSemaphore (SDL_sem *semaphore)
{
	int remaining_spins = WAIT_SPIN_COUNT;
	int result = 0;
	while ((result = SDL_SemTryWait (semaphore)) != 0)
	{
#ifdef USE_SSE2
		// Don't have to actually check for SSE2 support, the
		// instruction is backwards compatible and executes as a NOP
		_mm_pause ();
#endif
		if (--remaining_spins == 0)
		{
			break;
		}
	}
	if (result != 0)
		SDL_SemWait (semaphore);
}

/*
====================
CreateTaskQueue
====================
*/
static task_queue_t *CreateTaskQueue (uint32_t capacity)
{
	assert (capacity > 0u);
	assert ((capacity & (capacity - 1u)) == 0u); // Needs to be power of 2
	const size_t  alloc_size = sizeof (task_queue_t) + (sizeof (atomic_uint32_t) * (size_t)(capacity - 1u));
	task_queue_t *queue = (task_queue_t *)Mem_Alloc (alloc_size);
	queue->capacity_mask = capacity - 1u;
	queue->push_semaphore = SDL_CreateSemaphore (capacity - 1u);
	queue->pop_semaphore = SDL_CreateSemaphore (0u);
	return queue;
}

/*
====================
DestroyTaskQueue
====================
*/
static void DestroyTaskQueue (task_queue_t **queue_ptr)
{
	task_queue_t *queue = *queue_ptr;
	if (!queue)
		return;
	if (queue->push_semaphore)
		SDL_DestroySemaphore (queue->push_semaphore);
	if (queue->pop_semaphore)
		SDL_DestroySemaphore (queue->pop_semaphore);
	Mem_Free (queue);
	*queue_ptr = NULL;
}

/*
====================
TaskQueuePush
====================
*/
static inline void TaskQueuePush (task_queue_t *queue, uint32_t task_index)
{
	SpinWaitSemaphore (queue->push_semaphore);
	uint64_t state = Atomic_LoadUInt64 (&queue->state);
	uint64_t new_state;
	uint32_t head;
	qboolean cas_successful = false;
	do
	{
		head = (uint32_t)(state & queue->capacity_mask);
		const uint32_t tail = (uint32_t)(state >> 32) & queue->capacity_mask;
		const uint32_t next = (head + 1u) & queue->capacity_mask;
		if ((next == tail) || (Atomic_LoadUInt32 (&queue->task_indices[head]) != 0u))
		{
			state = Atomic_LoadUInt64 (&queue->state);
			continue;
		}
		// avoid overflow
		new_state = (state & (~0x80000000ull)) + 1ull;
		cas_successful = Atomic_CompareExchangeUInt64 (&queue->state, &state, new_state);
	} while (!cas_successful);

	ANNOTATE_HAPPENS_BEFORE (&queue->task_indices[head]);
	Atomic_StoreUInt32 (&queue->task_indices[head], task_index + 1u);
	SDL_SemPost (queue->pop_semaphore);
}

/*
====================
TaskQueueFinishPop
====================
*/
static inline uint32_t TaskQueueFinishPop (task_queue_t *queue)
{
	uint64_t state = Atomic_LoadUInt64 (&queue->state);
	uint64_t new_state;
	uint32_t tail;
	qboolean cas_successful = false;
	do
	{
		const uint32_t head = (uint32_t)(state & queue->capacity_mask);
		tail = (uint32_t)(state >> 32) & queue->capacity_mask;
		if ((head == tail) || (Atomic_LoadUInt32 (&queue->task_indices[tail]) == 0u))
		{
			state = Atomic_LoadUInt64 (&queue->state);
			continue;
		}
		// avoid overflow
		new_state = state + 0x100000000ull;
		cas_successful = Atomic_CompareExchangeUInt64 (&queue->state, &state, new_state);
	} while (!cas_successful);

	const uint32_t val = Atomic_LoadUInt32 (&queue->task_indices[tail]);
	Atomic_StoreUInt32 (&queue->task_indices[tail], 0u);
	SDL_SemPost (queue->push_semaphore);
	ANNOTATE_HAPPENS_AFTER (&queue->task_indices[tail]);

	return val - 1u;
}

/*
====================
TaskQueuePop
====================
*/
static inline uint32_t TaskQueuePop (task_queue_t *queue)
{
	SpinWaitSemaphore (queue->pop_semaphore);
	return TaskQueueFinishPop (queue);
}

/*
====================
TaskQueueTryPop
====================
*/
static inline qboolean TaskQueueTryPop (task_queue_t *queue, uint32_t *out_index)
{
	if (!queue || !out_index || SDL_SemTryWait (queue->pop_semaphore) != 0)
		return false;
	*out_index = TaskQueueFinishPop (queue);
	return true;
}

/*
====================
Task_IsZeroWork
====================
*/
static inline qboolean Task_IsZeroWork (const task_t *task)
{
	return (task->task_type == TASK_TYPE_NONE) ||
	       (task->task_type == TASK_TYPE_INDEXED && task->indexed_limit <= 0);
}

/*
====================
Task_ReleaseDependency
====================
*/
static void Task_ReleaseDependency (task_handle_t handle, uint32_t *finish_queue, int *finish_tail)
{
	const uint32_t task_index = IndexFromTaskHandle (handle);
	task_t        *task = &tasks[task_index];
	ANNOTATE_HAPPENS_BEFORE (task);
	if (Atomic_DecrementUInt32 (&task->remaining_dependencies) == 1u)
	{
		if (Task_IsZeroWork (task))
		{
			if (*finish_tail >= (int)MAX_PENDING_TASKS)
				Sys_Error ("Task_ReleaseDependency: finish queue overflow");
			finish_queue[(*finish_tail)++] = task_index;
			return;
		}
		const int num_task_workers = (task->task_type == TASK_TYPE_INDEXED)
			? (int)q_min ((uint32_t)task->indexed_limit, (uint32_t)num_workers)
			: 1;
		Atomic_StoreUInt32 (&task->remaining_workers, (uint32_t)num_task_workers);
		for (int i = 0; i < num_task_workers; ++i)
		{
			TaskQueuePush (executable_task_queue, task_index);
		}
	}
}

/*
====================
Task_CompleteTaskChain
====================
*/
static void Task_CompleteTaskChain (uint32_t *finish_queue, int finish_tail)
{
	for (int head = 0; head < finish_tail; ++head)
	{
		const uint32_t task_index = finish_queue[head];
		task_t        *task = &tasks[task_index];
		task_handle_t  deps[MAX_DEPENDENT_TASKS];

		SDL_LockMutex (task->epoch_mutex);
		const int num_deps = task->num_dependents;
		for (int i = 0; i < num_deps; ++i)
			deps[i] = task->dependent_task_handles[i];
		task->num_dependents = 0;
		if (++task->epoch >= EPOCH_WRAP)
			task->epoch = 0ULL;
		SDL_CondBroadcast (task->epoch_condition);
		SDL_UnlockMutex (task->epoch_mutex);

		for (int i = 0; i < num_deps; ++i)
			Task_ReleaseDependency (deps[i], finish_queue, &finish_tail);

		TaskQueuePush (free_task_queue, task_index);
	}
}

/*
====================
Task_ExecuteIndexed
====================
*/
static inline void Task_ExecuteIndexed (int worker_index, task_t *task, uint32_t task_index)
{
	for (int i = 0; i < num_workers; ++i)
	{
		const int       steal_worker_index = steal_worker_indices[worker_index + i];
		const int       counter_index = IndexedTaskCounterIndex (task_index, steal_worker_index);
		task_counter_t *counter = &indexed_task_counters[counter_index];
		uint32_t        index = 0u;
		while ((index = Atomic_IncrementUInt32 (&counter->index)) < counter->limit)
		{
			((task_indexed_func_t)task->func) ((int)index, task->payload);
		}
	}
}

/*
====================
Task_Worker
====================
*/
static int Task_Worker (void *data)
{
	const int worker_index = (int)(intptr_t)data;
	is_worker = true;
	current_worker_index = worker_index;

	while (true)
	{
		const uint32_t task_index = TaskQueuePop (executable_task_queue);
		if (task_index == TASK_INDEX_SHUTDOWN)
			break;

		task_t *task = &tasks[task_index];
		ANNOTATE_HAPPENS_AFTER (task);

		if (task->task_type == TASK_TYPE_SCALAR)
		{
			((task_func_t)task->func) (task->payload);
		}
		else if (task->task_type == TASK_TYPE_INDEXED)
		{
			Task_ExecuteIndexed (worker_index, task, task_index);
		}

#if defined(USE_HELGRIND)
		ANNOTATE_HAPPENS_BEFORE (task);
		const qboolean indexed_task = (task->task_type == TASK_TYPE_INDEXED);
		if (indexed_task)
		{
			// Helgrind needs to know about all threads
			// that participated in an indexed execution
			SDL_LockMutex (task->epoch_mutex);
			for (int i = 0; i < task->num_dependents; ++i)
			{
				const uint32_t dep_index = IndexFromTaskHandle (task->dependent_task_handles[i]);
				task_t        *dep_task = &tasks[dep_index];
				ANNOTATE_HAPPENS_BEFORE (dep_task);
			}
			SDL_UnlockMutex (task->epoch_mutex);
		}
#endif

		if (Atomic_DecrementUInt32 (&task->remaining_workers) == 1u)
		{
			uint32_t finish_queue[MAX_PENDING_TASKS];
			finish_queue[0] = task_index;
			Task_CompleteTaskChain (finish_queue, 1);
		}
	}

	current_worker_index = -1;
	is_worker = false;
	return 0;
}

/*
====================
Tasks_InitWithWorkerCount
====================
*/
static void ClearTaskTable (void)
{
	for (int i = 0; i < MAX_PENDING_TASKS; ++i)
	{
		task_t *task = &tasks[i];
		task->task_type = TASK_TYPE_NONE;
		task->num_dependents = 0;
		task->indexed_limit = 0;
		Atomic_StoreUInt32 (&task->remaining_workers, 0u);
		Atomic_StoreUInt32 (&task->remaining_dependencies, 0u);
		Atomic_StoreUInt32 (&task->user_submitted, 0u);
		task->epoch = 0u;
		task->func = NULL;
		task->debug_name = NULL;
		task->epoch_mutex = NULL;
		task->epoch_condition = NULL;
		for (size_t j = 0; j < sizeof (task->payload); ++j)
			task->payload[j] = 0u;
		for (int j = 0; j < MAX_DEPENDENT_TASKS; ++j)
			task->dependent_task_handles[j] = 0u;
	}
}

void Tasks_InitWithWorkerCount (int requested_workers)
{
	if (tasks_initialized)
		return;

	ClearTaskTable ();
	for (int i = 0; i < MAX_WORKERS; ++i)
		worker_threads[i] = NULL;
	free_task_queue = CreateTaskQueue (MAX_PENDING_TASKS);
	executable_task_queue = CreateTaskQueue (MAX_EXECUTABLE_TASKS);

	for (uint32_t task_index = 0u; task_index < (MAX_PENDING_TASKS - 1u); ++task_index)
	{
		TaskQueuePush (free_task_queue, task_index);
	}

	for (uint32_t task_index = 0u; task_index < MAX_PENDING_TASKS; ++task_index)
	{
		tasks[task_index].epoch_mutex = SDL_CreateMutex ();
		tasks[task_index].epoch_condition = SDL_CreateCond ();
	}

	num_workers = CLAMP (1, requested_workers, MAX_WORKERS);

	// Fill lookup table to avoid modulo in Task_ExecuteIndexed
	for (int i = 0; i < num_workers; ++i)
	{
		steal_worker_indices[i] = (uint8_t)i;
		steal_worker_indices[i + num_workers] = (uint8_t)i;
	}

	const size_t counter_bytes = sizeof (task_counter_t) * (size_t)num_workers * (size_t)MAX_PENDING_TASKS;
	indexed_task_counters = (task_counter_t *)Mem_Alloc (counter_bytes);

	tasks_initialized = true;
	for (int i = 0; i < num_workers; ++i)
	{
		worker_threads[i] = SDL_CreateThread (Task_Worker, "Task_Worker", (void *)(intptr_t)i);
		if (!worker_threads[i])
			Sys_Error ("Tasks_InitWithWorkerCount: failed to create worker thread %d", i);
	}
}

/*
====================
Tasks_Init
====================
*/
void Tasks_Init (void)
{
	int       requested = SDL_GetCPUCount ();
	const int parm = COM_CheckParm ("-workers");
	if (parm > 0 && (parm + 1) < com_argc)
	{
		const int parsed = atoi (com_argv[parm + 1]);
		if (parsed > 0)
			requested = parsed;
	}
	Tasks_InitWithWorkerCount (requested);
}

/*
====================
Tasks_Shutdown
====================
*/
void Tasks_Shutdown (void)
{
	if (!tasks_initialized)
		return;
	if (Tasks_IsWorker ())
		Sys_Error ("Tasks_Shutdown: cannot shut down from a worker thread");

	for (int i = 0; i < num_workers; ++i)
		TaskQueuePush (executable_task_queue, TASK_INDEX_SHUTDOWN);

	for (int i = 0; i < num_workers; ++i)
	{
		if (worker_threads[i])
		{
			SDL_WaitThread (worker_threads[i], NULL);
			worker_threads[i] = NULL;
		}
	}

	for (uint32_t task_index = 0u; task_index < MAX_PENDING_TASKS; ++task_index)
	{
		if (tasks[task_index].epoch_condition)
			SDL_DestroyCond (tasks[task_index].epoch_condition);
		if (tasks[task_index].epoch_mutex)
			SDL_DestroyMutex (tasks[task_index].epoch_mutex);
	}

	DestroyTaskQueue (&executable_task_queue);
	DestroyTaskQueue (&free_task_queue);
	if (indexed_task_counters)
	{
		Mem_Free (indexed_task_counters);
		indexed_task_counters = NULL;
	}

	ClearTaskTable ();
	num_workers = 0;
	tasks_initialized = false;
}

/*
====================
Tasks_NumWorkers
====================
*/
int Tasks_NumWorkers (void)
{
	return num_workers;
}

/*
====================
Tasks_IsWorker
====================
*/
qboolean Tasks_IsWorker (void)
{
	return is_worker;
}

/*
====================
Tasks_WorkerIndex
====================
*/
int Tasks_WorkerIndex (void)
{
	return is_worker ? current_worker_index : -1;
}

/*
====================
InitAllocatedTask
====================
*/
static task_handle_t InitAllocatedTask (uint32_t task_index)
{
	task_t *task = &tasks[task_index];
	SDL_LockMutex (task->epoch_mutex);
	Atomic_StoreUInt32 (&task->remaining_dependencies, 1u);
	Atomic_StoreUInt32 (&task->remaining_workers, 0u);
	Atomic_StoreUInt32 (&task->user_submitted, 0u);
	task->task_type = TASK_TYPE_NONE;
	task->num_dependents = 0;
	task->indexed_limit = 0;
	task->func = NULL;
	task->debug_name = NULL;
	const uint64_t epoch = task->epoch;
	SDL_UnlockMutex (task->epoch_mutex);
	return CreateTaskHandle (task_index, epoch);
}

/*
====================
Task_Allocate
====================
*/
task_handle_t Task_Allocate (void)
{
	return InitAllocatedTask (TaskQueuePop (free_task_queue));
}

/*
====================
Task_TryAllocate
====================
*/
task_handle_t Task_TryAllocate (void)
{
	if (!tasks_initialized || !free_task_queue)
		return INVALID_TASK_HANDLE;
	uint32_t task_index = 0u;
	if (!TaskQueueTryPop (free_task_queue, &task_index))
		return INVALID_TASK_HANDLE;
	return InitAllocatedTask (task_index);
}

/*
====================
Task_SetDebugName
====================
*/
void Task_SetDebugName (task_handle_t handle, const char *name)
{
	if (handle == INVALID_TASK_HANDLE)
		return;
	const uint32_t task_index = IndexFromTaskHandle (handle);
	tasks[task_index].debug_name = name;
}

/*
====================
Task_AssignFunc
====================
*/
void Task_AssignFunc (task_handle_t handle, task_func_t func, void *payload, size_t payload_size)
{
	if (handle == INVALID_TASK_HANDLE)
		Sys_Error ("Task_AssignFunc: invalid task handle");
	if (payload_size > MAX_PAYLOAD_SIZE)
		Sys_Error ("Task_AssignFunc: payload size %u exceeds %d", (unsigned)payload_size, MAX_PAYLOAD_SIZE);

	task_t *task = &tasks[IndexFromTaskHandle (handle)];
	task->task_type = TASK_TYPE_SCALAR;
	task->func = (void *)func;
	if (payload && payload_size > 0u)
		memcpy (&task->payload, payload, payload_size);
}

/*
====================
Task_AssignIndexedFunc
====================
*/
void Task_AssignIndexedFunc (task_handle_t handle, task_indexed_func_t func, uint32_t limit, void *payload, size_t payload_size)
{
	if (handle == INVALID_TASK_HANDLE)
		Sys_Error ("Task_AssignIndexedFunc: invalid task handle");
	if (payload_size > MAX_PAYLOAD_SIZE)
		Sys_Error ("Task_AssignIndexedFunc: payload size %u exceeds %d", (unsigned)payload_size, MAX_PAYLOAD_SIZE);

	const uint32_t task_index = IndexFromTaskHandle (handle);
	task_t        *task = &tasks[task_index];
	task->task_type = TASK_TYPE_INDEXED;
	task->func = (void *)func;
	task->indexed_limit = (int)limit;

	uint32_t       index = 0u;
	const uint32_t count_per_worker = (limit + (uint32_t)num_workers - 1u) / (uint32_t)num_workers;
	for (int worker_index = 0; worker_index < num_workers; ++worker_index)
	{
		const int       task_counter_index = IndexedTaskCounterIndex (task_index, worker_index);
		task_counter_t *counter = &indexed_task_counters[task_counter_index];
		Atomic_StoreUInt32 (&counter->index, q_min (index, limit));
		counter->limit = q_min (index + count_per_worker, limit);
		index += count_per_worker;
	}
	if (payload && payload_size > 0u)
		memcpy (&task->payload, payload, payload_size);
}

/*
====================
Task_Submit
====================
*/
void Task_Submit (task_handle_t handle)
{
	if (handle == INVALID_TASK_HANDLE)
		Sys_Error ("Task_Submit: invalid task handle");

	const uint32_t task_index = IndexFromTaskHandle (handle);
	task_t        *task = &tasks[task_index];
	const uint64_t handle_epoch = EpochFromTaskHandle (handle);

	SDL_LockMutex (task->epoch_mutex);
	if (task->epoch != handle_epoch)
	{
		SDL_UnlockMutex (task->epoch_mutex);
		Sys_Error ("Task_Submit: stale task handle");
	}
	if (Atomic_ExchangeUInt32 (&task->user_submitted, 1u) != 0u)
	{
		SDL_UnlockMutex (task->epoch_mutex);
		Sys_Error ("Task_Submit: task already submitted");
	}
	SDL_UnlockMutex (task->epoch_mutex);

	uint32_t finish_queue[MAX_PENDING_TASKS];
	int      finish_tail = 0;
	Task_ReleaseDependency (handle, finish_queue, &finish_tail);
	if (finish_tail > 0)
		Task_CompleteTaskChain (finish_queue, finish_tail);
}

/*
====================
Tasks_Submit
====================
*/
void Tasks_Submit (int num_handles, task_handle_t *handles)
{
	for (int i = 0; i < num_handles; ++i)
	{
		Task_Submit (handles[i]);
	}
}

/*
====================
Task_CheckAfterValid
====================
*/
static void Task_CheckAfterValid (task_handle_t after)
{
	const uint32_t after_index = IndexFromTaskHandle (after);
	const uint64_t after_epoch = EpochFromTaskHandle (after);
	task_t        *after_task = &tasks[after_index];

	if (Atomic_LoadUInt32 (&after_task->user_submitted) != 0u)
		Sys_Error ("Task_AddDependency: after task already submitted");

	SDL_LockMutex (after_task->epoch_mutex);
	const uint64_t live_epoch = after_task->epoch;
	SDL_UnlockMutex (after_task->epoch_mutex);

	if (live_epoch != after_epoch)
		Sys_Error ("Task_AddDependency: stale after task handle");
}

#if defined(_DEBUG)
/*
====================
Task_DebugHasPath
====================
*/
static qboolean Task_DebugHasPath (task_handle_t start, task_handle_t target)
{
	task_handle_t queue[MAX_PENDING_TASKS];
	uint64_t      visited[MAX_PENDING_TASKS / 64] = {0};
	int           head = 0;
	int           tail = 0;

	const uint32_t start_idx = IndexFromTaskHandle (start);
	visited[start_idx >> 6] |= (1ULL << (start_idx & 63u));
	queue[tail++] = start;

	while (head < tail)
	{
		const task_handle_t cur = queue[head++];
		const uint32_t      cur_idx = IndexFromTaskHandle (cur);
		const uint64_t      cur_epoch = EpochFromTaskHandle (cur);
		task_t             *cur_task = &tasks[cur_idx];
		task_handle_t       deps[MAX_DEPENDENT_TASKS];
		int                 num_deps = 0;

		SDL_LockMutex (cur_task->epoch_mutex);
		if (cur_task->epoch == cur_epoch)
		{
			num_deps = cur_task->num_dependents;
			for (int i = 0; i < num_deps; ++i)
				deps[i] = cur_task->dependent_task_handles[i];
		}
		SDL_UnlockMutex (cur_task->epoch_mutex);

		for (int i = 0; i < num_deps; ++i)
		{
			const task_handle_t dep = deps[i];
			if (dep == target)
				return true;
			const uint32_t dep_idx = IndexFromTaskHandle (dep);
			const uint64_t bit = (1ULL << (dep_idx & 63u));
			if ((visited[dep_idx >> 6] & bit) == 0ULL)
			{
				visited[dep_idx >> 6] |= bit;
				queue[tail++] = dep;
			}
		}
	}

	return false;
}
#endif

/*
====================
Task_AddDependency
====================
*/
void Task_AddDependency (task_handle_t before, task_handle_t after)
{
	if (before == INVALID_TASK_HANDLE || after == INVALID_TASK_HANDLE)
		Sys_Error ("Task_AddDependency: invalid task handle");
	if (before == after)
		Sys_Error ("Task_AddDependency: self-dependency detected");

	Task_CheckAfterValid (after);

#if defined(_DEBUG)
	if (Task_DebugHasPath (after, before))
		Sys_Error ("Task_AddDependency: dependency cycle detected");
#endif

	const uint32_t before_task_index = IndexFromTaskHandle (before);
	task_t        *before_task = &tasks[before_task_index];
	const uint64_t before_handle_task_epoch = EpochFromTaskHandle (before);
	SDL_LockMutex (before_task->epoch_mutex);
	if (before_task->epoch != before_handle_task_epoch)
	{
		ANNOTATE_HAPPENS_AFTER (before_task);
		SDL_UnlockMutex (before_task->epoch_mutex);
		return;
	}
	if (before_task->num_dependents >= MAX_DEPENDENT_TASKS)
	{
		SDL_UnlockMutex (before_task->epoch_mutex);
		Sys_Error ("Task_AddDependency: exceeded MAX_DEPENDENT_TASKS (%d)", MAX_DEPENDENT_TASKS);
	}
	before_task->dependent_task_handles[before_task->num_dependents] = after;
	before_task->num_dependents += 1;
	const uint32_t after_task_index = IndexFromTaskHandle (after);
	Atomic_IncrementUInt32 (&tasks[after_task_index].remaining_dependencies);
	SDL_UnlockMutex (before_task->epoch_mutex);
}

/*
====================
Tasks_DumpStallDiagnostics
====================
*/
void Tasks_DumpStallDiagnostics (task_handle_t waited_handle)
{
	if (!tasks_initialized)
		return;

	const uint32_t wait_idx = (waited_handle != INVALID_TASK_HANDLE) ? IndexFromTaskHandle (waited_handle) : 0u;
	const uint64_t wait_epoch = (waited_handle != INVALID_TASK_HANDLE) ? EpochFromTaskHandle (waited_handle) : 0ULL;
	Sys_Printf (
		"Tasks_DumpStallDiagnostics: waiting on handle=%llu (idx=%u, epoch=%llu, workers=%d)\n",
		(unsigned long long)waited_handle, wait_idx, (unsigned long long)wait_epoch, num_workers);

	int printed = 0;
	for (uint32_t i = 0u; i < MAX_PENDING_TASKS && printed < 16; ++i)
	{
		task_t *const  t = &tasks[i];
		const uint32_t rem_deps = Atomic_LoadUInt32 (&t->remaining_dependencies);
		const uint32_t rem_workers = Atomic_LoadUInt32 (&t->remaining_workers);
		if (rem_deps == 0u && rem_workers == 0u)
			continue;

		SDL_LockMutex (t->epoch_mutex);
		const uint64_t epoch = t->epoch;
		const char    *name = t->debug_name ? t->debug_name : "<unnamed>";
		const int      type = (int)t->task_type;
		const int      limit = t->indexed_limit;
		const int      ndeps = t->num_dependents;
		SDL_UnlockMutex (t->epoch_mutex);

		Sys_Printf (
			"  slot %u '%s': epoch=%llu type=%d limit=%d rem_deps=%u rem_workers=%u dependents=%d submitted=%u\n",
			i, name, (unsigned long long)epoch, type, limit, rem_deps, rem_workers, ndeps,
			Atomic_LoadUInt32 (&t->user_submitted));
		++printed;
	}
}

/*
====================
Tasks_SetWatchdogTimeoutMs
====================
*/
void Tasks_SetWatchdogTimeoutMs (uint32_t timeout_ms)
{
	tasks_watchdog_timeout_ms = timeout_ms;
}

/*
====================
Task_Join
====================
*/
qboolean Task_Join (task_handle_t handle, uint32_t timeout)
{
	if (Tasks_IsWorker ())
		Sys_Error ("Task_Join: cannot join from a worker thread");
	if (handle == INVALID_TASK_HANDLE)
		return true;

	task_t        *task = &tasks[IndexFromTaskHandle (handle)];
	const uint64_t handle_task_epoch = EpochFromTaskHandle (handle);
	qboolean       dumped_watchdog = false;

	SDL_LockMutex (task->epoch_mutex);
	while (task->epoch == handle_task_epoch)
	{
		const uint32_t wait_ms = (timeout == SDL_MUTEX_MAXWAIT && tasks_watchdog_timeout_ms > 0u)
			? tasks_watchdog_timeout_ms
			: timeout;
		if (SDL_CondWaitTimeout (task->epoch_condition, task->epoch_mutex, wait_ms) == SDL_MUTEX_TIMEDOUT)
		{
			if (timeout != SDL_MUTEX_MAXWAIT)
			{
				SDL_UnlockMutex (task->epoch_mutex);
				return false;
			}
			if (!dumped_watchdog)
			{
				dumped_watchdog = true;
				SDL_UnlockMutex (task->epoch_mutex);
				Tasks_DumpStallDiagnostics (handle);
				SDL_LockMutex (task->epoch_mutex);
			}
		}
	}
	SDL_UnlockMutex (task->epoch_mutex);
	ANNOTATE_HAPPENS_AFTER (task);
	return true;
}

#ifdef QR_TASKS_TEST_HOOKS
void Tasks_SeedEpochForTesting (uint64_t epoch)
{
	if (!tasks_initialized)
		return;
	const uint64_t clamped = epoch % EPOCH_WRAP;
	for (uint32_t i = 0u; i < MAX_PENDING_TASKS; ++i)
	{
		SDL_LockMutex (tasks[i].epoch_mutex);
		tasks[i].epoch = clamped;
		SDL_UnlockMutex (tasks[i].epoch_mutex);
	}
}
#endif
