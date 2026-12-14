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

#ifndef RT_RENDER_OWNERSHIP_H
#define RT_RENDER_OWNERSHIP_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline void RT_ResolveEffectiveEntityAngles (const float raw_angles[3], int is_view_entity, float out_angles[3])
{
	out_angles[0] = raw_angles[0];
	out_angles[1] = raw_angles[1];
	out_angles[2] = raw_angles[2];
	if (is_view_entity)
		out_angles[0] *= 0.3f;
}

typedef struct rt_ptr_dedup_s
{
	const void **keys;
	uint32_t    *stamps;
	uint32_t     mask;
	uint32_t     generation;
} rt_ptr_dedup_t;

static inline int RT_PtrDedupInit (rt_ptr_dedup_t *d, const void **keys_buf, uint32_t *stamps_buf,
                                   uint32_t capacity_pow2)
{
	if (d == NULL || keys_buf == NULL || stamps_buf == NULL)
		return 0;
	if (capacity_pow2 < 16u || (capacity_pow2 & (capacity_pow2 - 1u)) != 0u)
		return 0;

	memset (stamps_buf, 0, (size_t)capacity_pow2 * sizeof (uint32_t));
	d->keys = keys_buf;
	d->stamps = stamps_buf;
	d->mask = capacity_pow2 - 1u;
	d->generation = 1u;
	return 1;
}

static inline void RT_PtrDedupReset (rt_ptr_dedup_t *d)
{
	if (d == NULL || d->stamps == NULL)
		return;

	d->generation++;
	if (d->generation == 0u)
	{
		memset (d->stamps, 0, (size_t)(d->mask + 1u) * sizeof (uint32_t));
		d->generation = 1u;
	}
}

static inline uint32_t RT_PtrDedupHash (const void *ptr)
{
	uint64_t x = ((uint64_t)(uintptr_t)ptr) >> 3;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
	x ^= (x >> 31);
	return (uint32_t)(x ^ (x >> 32));
}

static inline int RT_PtrDedupTryInsert (rt_ptr_dedup_t *d, const void *ptr)
{
	if (d == NULL || d->keys == NULL || d->stamps == NULL || ptr == NULL)
		return 0;

	const uint32_t capacity = d->mask + 1u;
	uint32_t       slot = RT_PtrDedupHash (ptr) & d->mask;

	for (uint32_t probe = 0; probe < capacity; probe++)
	{
		if (d->stamps[slot] != d->generation)
		{
			d->stamps[slot] = d->generation;
			d->keys[slot] = ptr;
			return 1;
		}
		if (d->keys[slot] == ptr)
			return 0;
		slot = (slot + 1u) & d->mask;
	}

	return 0;
}

static inline int RT_ParticleAllocSlot (int *count, int *next_evict, int capacity)
{
	if (count == NULL || next_evict == NULL || capacity <= 0)
		return -1;

	if (*count < capacity)
		return (*count)++;

	int slot = *next_evict;
	if (slot < 0 || slot >= capacity)
		slot = 0;
	*next_evict = (slot + 1) % capacity;
	return slot;
}

static inline void RT_ParticleAdjustCursorAfterCompact (int *next_evict, int new_count)
{
	if (next_evict == NULL)
		return;
	if (new_count <= 0 || *next_evict < 0 || *next_evict >= new_count)
		*next_evict = 0;
}

typedef int (*rt_compact_pred_fn) (const void *elem, void *user_ctx);

static inline int RT_CompactFlatElements (void *base, size_t elem_size, int count, rt_compact_pred_fn is_alive,
                                          void *user_ctx)
{
	if (base == NULL || elem_size == 0u || count <= 0 || is_alive == NULL)
		return 0;

	unsigned char *bytes = (unsigned char *)base;
	int            write_idx = 0;

	for (int i = 0; i < count; i++)
	{
		unsigned char *src = bytes + (size_t)i * elem_size;
		if (is_alive (src, user_ctx))
		{
			if (write_idx != i)
				memcpy (bytes + (size_t)write_idx * elem_size, src, elem_size);
			write_idx++;
		}
	}

	return write_idx;
}

#ifdef __cplusplus
}
#endif

#endif // RT_RENDER_OWNERSHIP_H
