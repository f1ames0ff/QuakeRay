// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
//

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csetjmp>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "tasks.h"

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

extern "C" {
extern int    com_argc;
extern char **com_argv;
}

namespace
{

thread_local bool    g_capture_error = false;
thread_local jmp_buf g_error_jmp;
thread_local char    g_error_msg[256] = {};

std::mutex  g_log_mutex;
std::string g_sys_log;

void Require(bool cond, const char *msg)
{
    if (!cond)
    {
        throw std::runtime_error(msg);
    }
}

void ResetLog()
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_sys_log.clear();
}

std::string CopyLog()
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    return g_sys_log;
}

template <typename Fn>
bool ExpectSysError(Fn &&fn, const char *substr)
{
    g_error_msg[0] = '\0';
    g_capture_error = true;
    if (setjmp(g_error_jmp) != 0)
    {
        g_capture_error = false;
        return substr == nullptr || std::strstr(g_error_msg, substr) != nullptr;
    }
    fn();
    g_capture_error = false;
    return false;
}

struct ChainPayload
{
    std::atomic<uint32_t> *counter;
    uint32_t               expected_worker_bound;
    std::atomic<uint32_t> *bad_worker_index_count;
};

struct WatchdogPayload
{
    std::atomic<uint32_t> *flag;
};

struct IndexedWorkPayload
{
    std::atomic<uint32_t> *counts;
};

struct WorkerJoinTestPayload
{
    task_handle_t          target;
    std::atomic<uint32_t> *caught;
};

extern "C" void IncrementScalarTask(void *raw)
{
    auto *p = static_cast<ChainPayload *>(raw);
    const int wi = Tasks_WorkerIndex();
    if (!Tasks_IsWorker() || wi < 0 || static_cast<uint32_t>(wi) >= p->expected_worker_bound)
    {
        p->bad_worker_index_count->fetch_add(1u);
    }
    p->counter->fetch_add(1u);
}

extern "C" void UnbalancedIndexedTask(int index, void *raw)
{
    auto *p = static_cast<IndexedWorkPayload *>(raw);
    if (index == 0)
    {
        SDL_Delay(20);
    }
    p->counts[index].fetch_add(1u);
}

extern "C" void WatchdogProbeTask(void *raw)
{
    auto *p = static_cast<WatchdogPayload *>(raw);
    while (p->flag->load() == 0u)
    {
        SDL_Delay(5);
    }
}

extern "C" void WorkerJoinAttemptTask(void *raw)
{
    auto *p = static_cast<WorkerJoinTestPayload *>(raw);
    if (ExpectSysError([p]() { (void)Task_Join(p->target, SDL_MUTEX_MAXWAIT); }, "worker"))
    {
        p->caught->fetch_add(1u);
    }
}

void TestZeroWorkAndChainedDependents()
{
    Tasks_InitWithWorkerCount(4);
    Require(Tasks_NumWorkers() == 4, "expected 4 workers");
    Require(Tasks_WorkerIndex() == -1, "main thread must report worker index -1");

    for (int iter = 0; iter < 10000; ++iter)
    {
        std::atomic<uint32_t> ran{0};
        std::atomic<uint32_t> bad_wi{0};
        ChainPayload          payload{&ran, 4u, &bad_wi};

        task_handle_t empty_scalar = Task_Allocate();
        Task_SetDebugName(empty_scalar, "empty_none");
        task_handle_t zero_indexed = Task_AllocateAndAssignIndexedFunc(UnbalancedIndexedTask, 0u, nullptr, 0u);
        Task_SetDebugName(zero_indexed, "zero_indexed");
        task_handle_t downstream = Task_AllocateAndAssignFunc(IncrementScalarTask, &payload, sizeof(payload));
        Task_SetDebugName(downstream, "downstream");

        Task_AddDependency(empty_scalar, zero_indexed);
        Task_AddDependency(zero_indexed, downstream);

        if ((iter & 1) == 0)
        {
            task_handle_t batch[] = {empty_scalar, zero_indexed, downstream};
            Tasks_Submit(3, batch);
        }
        else
        {
            task_handle_t batch[] = {downstream, zero_indexed, empty_scalar};
            Tasks_Submit(3, batch);
        }

        Require(Task_Join(downstream, SDL_MUTEX_MAXWAIT) == true, "zero-work chain failed to complete");
        Require(ran.load() == 1u, "downstream task after zero-work chain must run exactly once");
        Require(bad_wi.load() == 0u, "worker index out of bounds");
    }

    Tasks_Shutdown();
}

void TestHighEpochsAndWorkerCounts()
{
    const int worker_counts[] = {1, 2, 4, 8, 32};
    for (int workers : worker_counts)
    {
        Tasks_InitWithWorkerCount(workers);
        Require(Tasks_NumWorkers() == workers, "worker count mismatch");
        Tasks_SeedEpochForTesting((1ULL << 32) + 7ULL);

        std::atomic<uint32_t> ran{0};
        std::atomic<uint32_t> bad_wi{0};
        ChainPayload          payload{&ran, static_cast<uint32_t>(workers), &bad_wi};

        task_handle_t prev = Task_AllocateAndAssignFunc(IncrementScalarTask, &payload, sizeof(payload));
        for (int link = 0; link < 16; ++link)
        {
            task_handle_t next = Task_AllocateAndAssignFunc(IncrementScalarTask, &payload, sizeof(payload));
            Task_AddDependency(prev, next);
            Task_Submit(prev);
            prev = next;
        }
        Task_Submit(prev);

        Require(Task_Join(prev, SDL_MUTEX_MAXWAIT) == true, "high-epoch chain join failed");
        Require(ran.load() == 17u, "high-epoch chain did not execute all tasks");
        Require(bad_wi.load() == 0u, "Tasks_WorkerIndex mismatch across worker pool");

        Tasks_Shutdown();
    }
}

void TestWorkStealingAndWideFanOut()
{
    Tasks_InitWithWorkerCount(4);

    constexpr int kItems = 256;
    std::vector<std::atomic<uint32_t>> item_counts(kItems);
    for (auto &c : item_counts)
    {
        c.store(0u);
    }

    IndexedWorkPayload wp{item_counts.data()};
    task_handle_t      indexed = Task_AllocateAndAssignIndexedFunc(UnbalancedIndexedTask, kItems, &wp, sizeof(wp));
    Task_SetDebugName(indexed, "unbalanced_indexed");

    std::atomic<uint32_t> fanout_done{0};
    std::atomic<uint32_t> bad_wi{0};
    ChainPayload          payload{&fanout_done, 4u, &bad_wi};
    constexpr int         kDependents = 48;

    task_handle_t barrier = Task_Allocate();
    std::vector<task_handle_t> deps;
    deps.reserve(kDependents);
    for (int i = 0; i < kDependents; ++i)
    {
        task_handle_t dep = Task_AllocateAndAssignFunc(IncrementScalarTask, &payload, sizeof(payload));
        Task_AddDependency(indexed, dep);
        Task_AddDependency(dep, barrier);
        deps.push_back(dep);
    }

    Task_Submit(indexed);
    Tasks_Submit(static_cast<int>(deps.size()), deps.data());
    Task_Submit(barrier);

    Require(Task_Join(barrier, SDL_MUTEX_MAXWAIT) == true, "wide fan-out barrier failed");
    Require(fanout_done.load() == static_cast<uint32_t>(kDependents), "not all 48 dependents ran");
    Require(bad_wi.load() == 0u, "invalid worker index during fan-out");

    for (int i = 0; i < kItems; ++i)
    {
        Require(item_counts[i].load() == 1u, "indexed work item executed wrong number of times");
    }

    Tasks_Shutdown();
}

void TestValidationGuards()
{
    Tasks_InitWithWorkerCount(2);

    task_handle_t a = Task_Allocate();
    Require(ExpectSysError([a]() { Task_AddDependency(a, a); }, "self-dependency"),
            "self-dependency must raise Sys_Error");

    task_handle_t b = Task_Allocate();
    Task_Submit(b);
    Require(ExpectSysError([a, b]() { Task_AddDependency(a, b); }, "already submitted"),
            "post-submit Task_AddDependency must raise Sys_Error");
    Task_Submit(a);
    Task_Join(a, SDL_MUTEX_MAXWAIT);
    Task_Join(b, SDL_MUTEX_MAXWAIT);

#if defined(_DEBUG)
    task_handle_t c1 = Task_Allocate();
    task_handle_t c2 = Task_Allocate();
    task_handle_t c3 = Task_Allocate();
    Task_AddDependency(c1, c2);
    Task_AddDependency(c2, c3);
    Require(ExpectSysError([c3, c1]() { Task_AddDependency(c3, c1); }, "cycle"),
            "cycle must raise Sys_Error in Debug builds");
    task_handle_t cycle_cleanup[] = {c1, c2, c3};
    Tasks_Submit(3, cycle_cleanup);
    Task_Join(c3, SDL_MUTEX_MAXWAIT);
#endif

    task_handle_t hub = Task_Allocate();
    std::vector<task_handle_t> fan(65);
    for (int i = 0; i < 65; ++i)
    {
        fan[i] = Task_Allocate();
        if (i < 64)
        {
            Task_AddDependency(hub, fan[i]);
        }
    }
    Require(ExpectSysError([hub, dep65 = fan[64]]() { Task_AddDependency(hub, dep65); }, "MAX_DEPENDENT_TASKS"),
            "exceeding 64 dependents must raise Sys_Error");
    Task_Submit(hub);
    Tasks_Submit(static_cast<int>(fan.size()), fan.data());
    for (task_handle_t f : fan)
    {
        Task_Join(f, SDL_MUTEX_MAXWAIT);
    }

    std::atomic<uint32_t> worker_caught{0};
    task_handle_t         never_waited = Task_Allocate();
    WorkerJoinTestPayload join_payload{never_waited, &worker_caught};
    task_handle_t         joiner = Task_AllocateAssignFuncAndSubmit(WorkerJoinAttemptTask, &join_payload, sizeof(join_payload));
    Task_Join(joiner, SDL_MUTEX_MAXWAIT);
    Task_Submit(never_waited);
    Task_Join(never_waited, SDL_MUTEX_MAXWAIT);
    Require(worker_caught.load() == 1u, "Task_Join from worker thread must raise Sys_Error");

    Tasks_Shutdown();
}

void TestWatchdogDiagnosticsAndCliWorkers()
{
    static char arg0[] = "task_runtime_tests";
    static char arg1[] = "-workers";
    static char arg2[] = "3";
    static char *argv_buf[] = {arg0, arg1, arg2, nullptr};
    com_argc = 3;
    com_argv = argv_buf;

    Tasks_Init();
    Require(Tasks_NumWorkers() == 3, "-workers 3 must initialize 3 workers");

    ResetLog();
    Tasks_SetWatchdogTimeoutMs(30u);

    std::atomic<uint32_t> barrier{0u};
    WatchdogPayload       pp{&barrier};
    task_handle_t         watched = Task_AllocateAndAssignFunc(WatchdogProbeTask, &pp, sizeof(pp));
    Task_SetDebugName(watched, "watchdog_probe_task");
    Task_Submit(watched);

    std::thread releaser([&barrier]() {
        SDL_Delay(110);
        barrier.store(1u);
    });
    Require(Task_Join(watched, SDL_MUTEX_MAXWAIT) == true, "watchdog task did not finish after release");
    releaser.join();

    const std::string log = CopyLog();
    Require(log.find("Tasks_DumpStallDiagnostics") != std::string::npos, "watchdog header missing");
    Require(log.find("watchdog_probe_task") != std::string::npos, "watchdog task debug name missing");

    Tasks_SetWatchdogTimeoutMs(5000u);
    com_argc = 0;
    com_argv = nullptr;
    Tasks_Shutdown();
}

struct AtomicCounterPayload
{
    std::atomic<int> *counter;
};

void IncrementAtomicCounter(void *raw)
{
    const auto *payload = static_cast<const AtomicCounterPayload *>(raw);
    payload->counter->fetch_add(1, std::memory_order_acq_rel);
}

void TestTryAllocateNonBlockingAndSaturated()
{
    Require(Task_TryAllocate() == INVALID_TASK_HANDLE,
            "Task_TryAllocate returns INVALID_TASK_HANDLE before init");

    Tasks_InitWithWorkerCount(4);

    std::atomic<int>     counter{0};
    AtomicCounterPayload payload{&counter};
    const task_handle_t  single = Task_TryAllocate();
    Require(single != INVALID_TASK_HANDLE, "Task_TryAllocate succeeds when pool initialized");
    Task_AssignFunc(single, IncrementAtomicCounter, &payload, sizeof(payload));
    Task_Submit(single);
    Require(Task_Join(single, 5000u), "Task_TryAllocate task completes cleanly");
    Require(counter.load(std::memory_order_acquire) == 1, "Task_TryAllocate task executed");

    std::vector<task_handle_t> held;
    held.reserve(512u);
    for (int i = 0; i < 1024; ++i)
    {
        const task_handle_t slot = Task_TryAllocate();
        if (slot == INVALID_TASK_HANDLE)
            break;
        held.push_back(slot);
    }
    Require(!held.empty(), "Task_TryAllocate allocates free slots until exhaustion");
    Require(Task_TryAllocate() == INVALID_TASK_HANDLE,
            "Task_TryAllocate returns INVALID_TASK_HANDLE when saturated without blocking");

    for (const task_handle_t slot : held)
    {
        Task_Submit(slot);
        Require(Task_Join(slot, 5000u), "held slot drains cleanly");
    }

    const task_handle_t recovered = Task_TryAllocate();
    Require(recovered != INVALID_TASK_HANDLE, "Task_TryAllocate recovers slots after drain");
    Task_Submit(recovered);
    Require(Task_Join(recovered, 5000u), "recovered slot drains cleanly");

    Tasks_Shutdown();
}

} // namespace

extern "C" {

int    com_argc = 0;
char **com_argv = nullptr;

int COM_CheckParm(const char *parm)
{
    for (int i = 1; i < com_argc; ++i)
    {
        if (com_argv[i] && std::strcmp(parm, com_argv[i]) == 0)
            return i;
    }
    return 0;
}

void *Mem_Alloc(const size_t size)
{
    return std::calloc(1u, size > 0u ? size : 1u);
}

void Mem_Free(const void *ptr)
{
    std::free(const_cast<void *>(ptr));
}

void Sys_Printf(const char *fmt, ...)
{
    char    buf[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_sys_log += buf;
}

FUNC_NORETURN void Sys_Error(const char *error, ...)
{
    char    buf[256];
    va_list args;
    va_start(args, error);
    std::vsnprintf(buf, sizeof(buf), error, args);
    va_end(args);

    if (g_capture_error)
    {
        std::snprintf(g_error_msg, sizeof(g_error_msg), "%s", buf);
        std::longjmp(g_error_jmp, 1);
    }

    std::fprintf(stderr, "Sys_Error: %s\n", buf);
    std::abort();
}

} // extern "C"

int main()
{
    try
    {
        TestZeroWorkAndChainedDependents();
        TestHighEpochsAndWorkerCounts();
        TestWorkStealingAndWideFanOut();
        TestValidationGuards();
        TestWatchdogDiagnosticsAndCliWorkers();
        TestTryAllocateNonBlockingAndSaturated();
        std::printf("task_runtime_tests: ALL PASSED\n");
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::fprintf(stderr, "task_runtime_tests FAILED: %s\n", ex.what());
        return 1;
    }
}
