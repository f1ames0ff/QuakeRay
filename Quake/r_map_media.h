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

#ifndef R_MAP_MEDIA_H
#define R_MAP_MEDIA_H

#include <qray/qray.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define R_MAP_MEDIA_CONTENTS_EMPTY (-1)
#define R_MAP_MEDIA_CONTENTS_SOLID (-2)
#define R_MAP_MEDIA_CONTENTS_WATER (-3)
#define R_MAP_MEDIA_CONTENTS_SLIME (-4)
#define R_MAP_MEDIA_CONTENTS_LAVA  (-5)

typedef struct
{
	float normal[3];
	float dist;
	int   type;
} r_map_media_plane_t;

typedef struct
{
	int   contents;
	int   plane_index;
	int   children[2]; /* >= 0: node index; < 0: bitwise-not (~leaf_index) */
	float minmaxs[6];
} r_map_media_node_t;

typedef struct
{
	int   contents;
	float minmaxs[6];
	int   is_tele_only;
} r_map_media_leaf_t;

typedef struct
{
	const r_map_media_plane_t *planes;
	size_t                     num_planes;
	const r_map_media_node_t  *nodes;
	size_t                     num_nodes;
	const r_map_media_leaf_t  *leafs;
	size_t                     num_leafs;
} r_map_media_bsp_t;

typedef struct
{
	float                min[3];
	float                max[3];
	QrParticleMediumKind kind;
} r_map_media_box_t;

size_t R_MapMedia_BuildBoxes (const r_map_media_bsp_t *bsp, r_map_media_box_t *outBoxes, size_t maxOutBoxes);

#ifdef __cplusplus
}
#endif

#endif /* R_MAP_MEDIA_H */
