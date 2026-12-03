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

#ifndef QR_MESH_CUT_H
#define QR_MESH_CUT_H

#include "qr_rig.h"
#include "qray/qray.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_CUT_MAX_HULL_POINTS 48u
#define QR_CUT_MAX_PIECES      16u

typedef struct qr_cut_surf_in_s
{
	uint32_t        first_vert;
	uint32_t        num_verts;
	uint32_t        num_indices;
	const uint32_t *local_indices; /* matches model rtindices + surface firstindex */
} qr_cut_surf_in_t;

typedef struct qr_cut_mesh_in_s
{
	const qr_rig_t         *rig;
	const QrVertex         *template_verts; /* read texCoord + packedColor only */
	uint32_t                num_template_verts;
	const qr_cut_surf_in_t *surfaces;
	uint32_t                num_surfaces;
	float                   meat_uv_box[4]; /* u_min, v_min, u_max, v_max */
} qr_cut_mesh_in_t;

typedef struct qr_cut_vert_s
{
	float          uv[2];
	uint32_t       color;
	qr_vert_skin_t skin; /* bind_pos, bind_normal in QU + 4 bone weights */
} qr_cut_vert_t;

typedef struct qr_cut_surface_s
{
	qr_cut_vert_t *verts;
	uint32_t       num_verts;
	uint32_t      *indices;
	uint32_t       num_indices;
} qr_cut_surface_t;

typedef struct qr_cut_piece_s
{
	qr_cut_surface_t *surfaces;
	uint32_t          num_surfaces;
	qr_cut_surface_t  meat_cap;
	uint64_t          part_mask;
	int               root_part;
	uint8_t           root_bone;
	float             bind_com_qu[3];
	float             hull_pts_local_qu[QR_CUT_MAX_HULL_POINTS * 3u];
	uint32_t          num_hull_pts;
	float             half_extents_qu[3];
} qr_cut_piece_t;

int QR_MeshCut_BuildInitialPiece (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_piece);
int QR_MeshCut_SeverPieceByPart (const qr_rig_t *rig, const qr_cut_piece_t *src_piece, int target_part,
                                 const float meat_uv_box[4], qr_cut_piece_t *out_proximal,
                                 qr_cut_piece_t *out_distal);
int QR_MeshCut_SeverLimb (const qr_cut_mesh_in_t *in, int target_part, qr_cut_piece_t *out_body,
                          qr_cut_piece_t *out_limb);
int QR_MeshCut_DismemberPiece (const qr_rig_t *rig, const qr_cut_piece_t *src_torso, const float meat_uv_box[4],
                               qr_cut_piece_t *out_pieces, uint32_t max_pieces);
int QR_MeshCut_DismemberFullBody (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_pieces, uint32_t max_pieces);
int QR_MeshCut_ExtractDetachedWeapons (const qr_rig_t *rig, qr_cut_piece_t *io_body, qr_cut_piece_t *out_weapons,
                                       uint32_t max_weapons, int *out_body_modified);
void QR_MeshCut_FinalizePieceBounds (const qr_rig_t *rig, const float *bone_world_mats12, qr_cut_piece_t *piece);
void QR_MeshCut_EvalSurface (const qr_cut_surface_t *surf, const float *bone_world_mats12, uint32_t num_bones,
                             const float *inv_root_mat12, QrVertex *out_verts);
void QR_MeshCut_FreePiece (qr_cut_piece_t *piece);
void QR_MeshCut_FreePieces (qr_cut_piece_t *pieces, uint32_t count);

#ifdef __cplusplus
}
#endif

#endif // QR_MESH_CUT_H
