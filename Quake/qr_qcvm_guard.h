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
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#ifndef QR_QCVM_GUARD_H
#define QR_QCVM_GUARD_H

#include <stddef.h>

typedef struct qcvm_s qcvm_t;
typedef void (*qr_qcvm_switch_fn) (qcvm_t *nvm);

static inline qcvm_t *QR_QCVM_PushTarget (qcvm_t *cur_vm, qcvm_t *target_vm, qr_qcvm_switch_fn switch_fn)
{
	if (cur_vm != target_vm)
	{
		if (cur_vm != NULL)
			switch_fn (NULL);
		switch_fn (target_vm);
	}
	return cur_vm;
}

static inline void QR_QCVM_PopTarget (qcvm_t *prev_vm, qcvm_t *target_vm, qr_qcvm_switch_fn switch_fn)
{
	if (prev_vm != target_vm)
	{
		switch_fn (NULL);
		if (prev_vm != NULL)
			switch_fn (prev_vm);
	}
}

#endif /* QR_QCVM_GUARD_H */
