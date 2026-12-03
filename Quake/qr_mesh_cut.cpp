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

#include "qr_mesh_cut.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{

struct Vec2
{
	float x = 0.0f, y = 0.0f;
};

struct Vec3
{
	float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline Vec3 Sub3 (const Vec3 &a, const Vec3 &b)
{
	return {a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3 Add3 (const Vec3 &a, const Vec3 &b)
{
	return {a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3 Scale3 (const Vec3 &a, float s)
{
	return {a.x * s, a.y * s, a.z * s};
}

inline float Dot3 (const Vec3 &a, const Vec3 &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross3 (const Vec3 &a, const Vec3 &b)
{
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

inline float LenSq3 (const Vec3 &a)
{
	return Dot3 (a, a);
}

inline float Len3 (const Vec3 &a)
{
	return std::sqrt (Dot3 (a, a));
}

inline Vec3 Norm3 (const Vec3 &a, const Vec3 &fb)
{
	const float l = Len3 (a);
	if (l <= 1e-6f)
		return fb;
	return {a.x / l, a.y / l, a.z / l};
}

inline void TransformPointMat12 (const float m[12], const float p[3], float out[3])
{
	out[0] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
	out[1] = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
	out[2] = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
}

inline void TransformDirMat12 (const float m[12], const float d[3], float out[3])
{
	out[0] = m[0] * d[0] + m[1] * d[1] + m[2] * d[2];
	out[1] = m[4] * d[0] + m[5] * d[1] + m[6] * d[2];
	out[2] = m[8] * d[0] + m[9] * d[1] + m[10] * d[2];
}

void ComputeBasisFromNormal (const Vec3 &n, Vec3 &out_t, Vec3 &out_b)
{
	const Vec3 ref = (std::fabs (n.z) < 0.9f) ? Vec3 {0.0f, 0.0f, 1.0f} : Vec3 {1.0f, 0.0f, 0.0f};
	out_t = Norm3 (Cross3 (ref, n), {1.0f, 0.0f, 0.0f});
	out_b = Norm3 (Cross3 (n, out_t), {0.0f, 1.0f, 0.0f});
}

int BoneToPartIdx (const qr_rig_t *rig, uint8_t b)
{
	int cur = static_cast<int> (b);
	for (int hop = 0; hop < 8 && cur >= 0 && cur < static_cast<int> (rig->num_bones); hop++)
	{
		if (rig->bones[cur].phys_part >= 0)
			return rig->bones[cur].phys_part;
		if (rig->bones[cur].follow_bone >= 0)
			cur = rig->bones[cur].follow_bone;
		else
			cur = rig->bones[cur].parent;
	}
	return 0;
}

float SubtreeWeightSum (const qr_rig_t *rig, const qr_vert_skin_t &skin, uint64_t mask)
{
	float sum = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] <= 0.0f)
			continue;
		const int p = BoneToPartIdx (rig, skin.bone_idx[k]);
		if (p >= 0 && p < 64 && (mask & (1ull << static_cast<uint32_t> (p))) != 0ull)
			sum += skin.weight[k];
	}
	return sum;
}

void AddFallbackSkinWeight (qr_vert_skin_t &skin, uint8_t fallback_bone, float extra)
{
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.bone_idx[k] == fallback_bone && skin.weight[k] > 0.0f)
		{
			skin.weight[k] += extra;
			return;
		}
	}
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] == 0.0f)
		{
			skin.bone_idx[k] = fallback_bone;
			skin.weight[k] = extra;
			return;
		}
	}
}

void RemapVertexSkinToSide (const qr_rig_t *rig, qr_vert_skin_t &skin, uint64_t target_mask, bool keep_target,
                            uint8_t fallback_bone)
{
	float kept_sum = 0.0f;
	float removed_sum = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] <= 0.0f)
			continue;
		const int  p = BoneToPartIdx (rig, skin.bone_idx[k]);
		const bool in_target = (p >= 0 && p < 64 && (target_mask & (1ull << static_cast<uint32_t> (p))) != 0ull);
		if (in_target == keep_target)
			kept_sum += skin.weight[k];
		else
		{
			removed_sum += skin.weight[k];
			skin.weight[k] = 0.0f;
		}
	}

	if (kept_sum <= 1e-4f)
	{
		skin.bone_idx[0] = fallback_bone;
		skin.weight[0] = 1.0f;
		for (int k = 1; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
			skin.weight[k] = 0.0f;
		return;
	}
	if (removed_sum > 1e-4f)
		AddFallbackSkinWeight (skin, fallback_bone, removed_sum);

	float total = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		total += skin.weight[k];
	if (total > 1e-6f)
	{
		const float inv = 1.0f / total;
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
			skin.weight[k] *= inv;
	}
}

qr_cut_vert_t MakeRigidCapVert (const Vec3 &pos, const Vec3 &nrm, const Vec2 &uv, uint8_t bone_idx)
{
	qr_cut_vert_t v {};
	v.uv[0] = uv.x;
	v.uv[1] = uv.y;
	v.color = 0xFFFFFFFFu;
	v.skin.bone_idx[0] = bone_idx;
	v.skin.weight[0] = 1.0f;
	v.skin.bind_pos[0] = pos.x;
	v.skin.bind_pos[1] = pos.y;
	v.skin.bind_pos[2] = pos.z;
	v.skin.bind_normal[0] = nrm.x;
	v.skin.bind_normal[1] = nrm.y;
	v.skin.bind_normal[2] = nrm.z;
	return v;
}

qr_cut_vert_t LerpCutVert (const qr_cut_vert_t &a, const qr_cut_vert_t &b, float t)
{
	qr_cut_vert_t out {};
	const float   u = 1.0f - t;
	out.uv[0] = a.uv[0] * u + b.uv[0] * t;
	out.uv[1] = a.uv[1] * u + b.uv[1] * t;
	out.color = (t < 0.5f) ? a.color : b.color;
	for (int k = 0; k < 3; k++)
	{
		out.skin.bind_pos[k] = a.skin.bind_pos[k] * u + b.skin.bind_pos[k] * t;
		out.skin.bind_normal[k] = a.skin.bind_normal[k] * u + b.skin.bind_normal[k] * t;
	}
	const Vec3 n = Norm3 ({out.skin.bind_normal[0], out.skin.bind_normal[1], out.skin.bind_normal[2]}, {0, 0, 1});
	out.skin.bind_normal[0] = n.x;
	out.skin.bind_normal[1] = n.y;
	out.skin.bind_normal[2] = n.z;

	struct BW
	{
		uint8_t bone;
		float   w;
	};
	std::array<BW, 8> merged {};
	int               mc = 0;
	auto              accum = [&] (const qr_vert_skin_t &src, float scale) {
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			if (src.weight[k] <= 0.0f)
				continue;
			bool found = false;
			for (int j = 0; j < mc; j++)
			{
				if (merged[j].bone == src.bone_idx[k])
				{
					merged[j].w += src.weight[k] * scale;
					found = true;
					break;
				}
			}
			if (!found && mc < 8)
				merged[mc++] = {src.bone_idx[k], src.weight[k] * scale};
		}
	};
	accum (a.skin, u);
	accum (b.skin, t);
	std::sort (merged.begin (), merged.begin () + mc, [] (const BW &x, const BW &y) { return x.w > y.w; });

	float sum = 0.0f;
	const int take = std::min (mc, static_cast<int> (QR_RIG_MAX_WEIGHTS));
	for (int k = 0; k < take; k++)
		sum += merged[k].w;
	if (sum > 1e-6f)
	{
		for (int k = 0; k < take; k++)
		{
			out.skin.bone_idx[k] = merged[k].bone;
			out.skin.weight[k] = merged[k].w / sum;
		}
	}
	else
		out.skin.weight[0] = 1.0f;
	return out;
}

struct SurfBuild
{
	std::vector<qr_cut_vert_t> verts;
	std::vector<uint32_t>      indices;
	std::vector<int32_t>       src_remap;
};

uint32_t PushRemappedVert (const qr_rig_t *rig, const qr_cut_surface_t &src_surf, uint32_t src_v, uint64_t mask,
                           bool keep_target, uint8_t fb_bone, SurfBuild &dst)
{
	if (dst.src_remap[src_v] >= 0)
		return static_cast<uint32_t> (dst.src_remap[src_v]);
	qr_cut_vert_t v = src_surf.verts[src_v];
	RemapVertexSkinToSide (rig, v.skin, mask, keep_target, fb_bone);
	const uint32_t id = static_cast<uint32_t> (dst.verts.size ());
	dst.verts.push_back (v);
	dst.src_remap[src_v] = static_cast<int32_t> (id);
	return id;
}

void EmitSplitTriangles (const uint32_t count, const uint32_t ids[4], SurfBuild &dst)
{
	if (count < 3u)
		return;
	dst.indices.push_back (ids[0]);
	dst.indices.push_back (ids[1]);
	dst.indices.push_back (ids[2]);
	if (count == 4u)
	{
		dst.indices.push_back (ids[0]);
		dst.indices.push_back (ids[2]);
		dst.indices.push_back (ids[3]);
	}
}

qr_cut_vert_t MakeCrossingVert (const qr_cut_vert_t &va, const qr_cut_vert_t &vb, float t, const Vec3 &pos3,
                                uint8_t rigid_bone)
{
	qr_cut_vert_t v = LerpCutVert (va, vb, t);
	v.skin.bind_pos[0] = pos3.x;
	v.skin.bind_pos[1] = pos3.y;
	v.skin.bind_pos[2] = pos3.z;
	v.skin.bone_idx[0] = rigid_bone;
	v.skin.weight[0] = 1.0f;
	for (int q = 1; q < static_cast<int> (QR_RIG_MAX_WEIGHTS); q++)
		v.skin.weight[q] = 0.0f;
	return v;
}

struct CutPlaneCfg
{
	const qr_rig_t *rig;
	Vec3            plane_pos;
	Vec3            plane_n;
	uint64_t        target_mask;
	uint8_t         prox_bone;
	uint8_t         dist_bone;
};

using WeldGridMap = std::unordered_map<uint64_t, std::vector<uint32_t>>;

uint64_t PackWeldCellKey (int ix, int iy, int iz)
{
	const uint64_t ux = static_cast<uint64_t> (ix + 524288) & 0xFFFFFull;
	const uint64_t uy = static_cast<uint64_t> (iy + 524288) & 0xFFFFFull;
	const uint64_t uz = static_cast<uint64_t> (iz + 524288) & 0xFFFFFull;
	return (ux << 40) | (uy << 20) | uz;
}

uint32_t WeldPosInGrid (const Vec3 &p, float eps, std::vector<Vec3> &canon, WeldGridMap &grid)
{
	const float cell_inv = 1.0f / std::max (eps, 0.25f);
	const float eps2 = eps * eps;
	const int   cx = static_cast<int> (std::floor (p.x * cell_inv));
	const int   cy = static_cast<int> (std::floor (p.y * cell_inv));
	const int   cz = static_cast<int> (std::floor (p.z * cell_inv));

	for (int dx = -1; dx <= 1; dx++)
	{
		for (int dy = -1; dy <= 1; dy++)
		{
			for (int dz = -1; dz <= 1; dz++)
			{
				const auto it = grid.find (PackWeldCellKey (cx + dx, cy + dy, cz + dz));
				if (it == grid.end ())
					continue;
				for (uint32_t wid : it->second)
				{
					if (LenSq3 (Sub3 (canon[wid], p)) <= eps2)
						return wid;
				}
			}
		}
	}

	const uint32_t nid = static_cast<uint32_t> (canon.size ());
	canon.push_back (p);
	grid[PackWeldCellKey (cx, cy, cz)].push_back (nid);
	return nid;
}

struct WeldedCutField
{
	std::vector<Vec3>                          canon_pos;
	std::vector<float>                         canon_s;
	std::vector<std::vector<uint32_t>>         surf_v2w;
	std::unordered_map<uint64_t, uint32_t>     cross_map;
	std::vector<Vec3>                          cross_pos;
	std::vector<std::pair<uint32_t, uint32_t>> dir_edges;
};

void BuildWeldedCutField (const CutPlaneCfg &cfg, const qr_cut_piece_t &src, WeldedCutField &out_wf)
{
	WeldGridMap        grid;
	std::vector<float> canon_wmax;
	out_wf.surf_v2w.resize (src.num_surfaces);

	for (uint32_t s = 0u; s < src.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = src.surfaces[s];
		out_wf.surf_v2w[s].resize (ss.num_verts, 0u);
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const Vec3     p {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1],
			                  ss.verts[v].skin.bind_pos[2]};
			const uint32_t w = WeldPosInGrid (p, 0.05f, out_wf.canon_pos, grid);
			out_wf.surf_v2w[s][v] = w;
			if (w >= canon_wmax.size ())
				canon_wmax.resize (w + 1u, 0.0f);
			const float ws = SubtreeWeightSum (cfg.rig, ss.verts[v].skin, cfg.target_mask);
			canon_wmax[w] = std::max (canon_wmax[w], ws);
		}
	}

	out_wf.canon_s.resize (out_wf.canon_pos.size (), 0.0f);
	for (size_t w = 0u; w < out_wf.canon_pos.size (); w++)
	{
		const float d_plane = Dot3 (Sub3 (out_wf.canon_pos[w], cfg.plane_pos), cfg.plane_n);
		const float w_sub = canon_wmax[w];
		const float penalty = (w_sub < 0.45f) ? (((0.45f - w_sub) / 0.45f) * 180.0f) : 0.0f;
		float       sv = d_plane - penalty;
		if (std::fabs (sv) < 1e-4f)
			sv = -1e-4f;
		out_wf.canon_s[w] = sv;
	}
}

uint32_t GetOrCreateCrossId (uint32_t wi, uint32_t wj, WeldedCutField &wf)
{
	const uint32_t wlo = std::min (wi, wj);
	const uint32_t whi = std::max (wi, wj);
	const uint64_t key = (static_cast<uint64_t> (wlo) << 32) | static_cast<uint64_t> (whi);
	const auto     it = wf.cross_map.find (key);
	if (it != wf.cross_map.end ())
		return it->second;

	const float slo = wf.canon_s[wlo];
	const float shi = wf.canon_s[whi];
	const float denom = slo - shi;
	const float t = (std::fabs (denom) > 1e-6f) ? std::clamp (slo / denom, 0.0f, 1.0f) : 0.5f;
	const Vec3  mp = Add3 (wf.canon_pos[wlo], Scale3 (Sub3 (wf.canon_pos[whi], wf.canon_pos[wlo]), t));
	const uint32_t cid = static_cast<uint32_t> (wf.cross_pos.size ());
	wf.cross_pos.push_back (mp);
	wf.cross_map[key] = cid;
	return cid;
}

struct SurfSliceCtx
{
	const CutPlaneCfg                                      &cfg;
	const qr_cut_surface_t                                 &src_surf;
	const std::vector<uint32_t>                            &v2w;
	WeldedCutField                                         &wf;
	SurfBuild                                              &prox;
	SurfBuild                                              &dist;
	std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> surf_cross;
};

void EmitEdgeCrossingVert (SurfSliceCtx &ctx, uint32_t vi, uint32_t vj, uint32_t cid, uint32_t &out_pvid,
                           uint32_t &out_dvid)
{
	const auto it = ctx.surf_cross.find (static_cast<uint64_t> (cid));
	if (it != ctx.surf_cross.end ())
	{
		out_pvid = it->second.first;
		out_dvid = it->second.second;
		return;
	}

	const float si = ctx.wf.canon_s[ctx.v2w[vi]];
	const float sj = ctx.wf.canon_s[ctx.v2w[vj]];
	const float denom = si - sj;
	const float t_edge = (std::fabs (denom) > 1e-6f) ? std::clamp (si / denom, 0.0f, 1.0f) : 0.5f;
	qr_cut_vert_t mp = MakeCrossingVert (ctx.src_surf.verts[vi], ctx.src_surf.verts[vj], t_edge,
	                                     ctx.wf.cross_pos[cid], ctx.cfg.prox_bone);
	qr_cut_vert_t md = mp;
	md.skin.bone_idx[0] = ctx.cfg.dist_bone;

	out_pvid = static_cast<uint32_t> (ctx.prox.verts.size ());
	ctx.prox.verts.push_back (mp);
	out_dvid = static_cast<uint32_t> (ctx.dist.verts.size ());
	ctx.dist.verts.push_back (md);
	ctx.surf_cross[static_cast<uint64_t> (cid)] = {out_pvid, out_dvid};
}

void PushWholeTriIndices (const CutPlaneCfg &cfg, const qr_cut_surface_t &src_surf, const uint32_t tri_idx[3],
                          bool to_dist, uint8_t fb_bone, SurfBuild &dst)
{
	for (int k = 0; k < 3; k++)
		dst.indices.push_back (
			PushRemappedVert (cfg.rig, src_surf, tri_idx[k], cfg.target_mask, to_dist, fb_bone, dst));
}

void ClipFieldTriangle (SurfSliceCtx &ctx, const uint32_t tri_idx[3])
{
	const float s[3] = {
		ctx.wf.canon_s[ctx.v2w[tri_idx[0]]],
		ctx.wf.canon_s[ctx.v2w[tri_idx[1]]],
		ctx.wf.canon_s[ctx.v2w[tri_idx[2]]],
	};

	if (s[0] < 0.0f && s[1] < 0.0f && s[2] < 0.0f)
	{
		PushWholeTriIndices (ctx.cfg, ctx.src_surf, tri_idx, false, ctx.cfg.prox_bone, ctx.prox);
		return;
	}
	if (s[0] >= 0.0f && s[1] >= 0.0f && s[2] >= 0.0f)
	{
		PushWholeTriIndices (ctx.cfg, ctx.src_surf, tri_idx, true, ctx.cfg.dist_bone, ctx.dist);
		return;
	}

	uint32_t pids[4] {}, dids[4] {};
	uint32_t pc = 0u, dc = 0u;
	int      c_enter = -1, c_exit = -1;

	for (int i = 0; i < 3; i++)
	{
		const int  j = (i + 1) % 3;
		const bool in_i = (s[i] >= 0.0f);
		if (!in_i)
			pids[pc++] = PushRemappedVert (ctx.cfg.rig, ctx.src_surf, tri_idx[i], ctx.cfg.target_mask, false,
			                               ctx.cfg.prox_bone, ctx.prox);
		else
			dids[dc++] = PushRemappedVert (ctx.cfg.rig, ctx.src_surf, tri_idx[i], ctx.cfg.target_mask, true,
			                               ctx.cfg.dist_bone, ctx.dist);

		if (in_i != (s[j] >= 0.0f))
		{
			const uint32_t cid = GetOrCreateCrossId (ctx.v2w[tri_idx[i]], ctx.v2w[tri_idx[j]], ctx.wf);
			uint32_t       pvid = 0u, dvid = 0u;
			EmitEdgeCrossingVert (ctx, tri_idx[i], tri_idx[j], cid, pvid, dvid);
			pids[pc++] = pvid;
			dids[dc++] = dvid;
			if (!in_i)
				c_enter = static_cast<int> (cid);
			else
				c_exit = static_cast<int> (cid);
		}
	}

	EmitSplitTriangles (pc, pids, ctx.prox);
	EmitSplitTriangles (dc, dids, ctx.dist);
	if (c_enter >= 0 && c_exit >= 0 && c_enter != c_exit)
		ctx.wf.dir_edges.emplace_back (static_cast<uint32_t> (c_exit), static_cast<uint32_t> (c_enter));
}

float Cross2 (const Vec2 &o, const Vec2 &a, const Vec2 &b)
{
	return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

bool PointInTri2D (const Vec2 &p, const Vec2 &a, const Vec2 &b, const Vec2 &c)
{
	const float c0 = Cross2 (a, b, p);
	const float c1 = Cross2 (b, c, p);
	const float c2 = Cross2 (c, a, p);
	return (c0 >= -1e-5f && c1 >= -1e-5f && c2 >= -1e-5f);
}

void BuildConvexHullIndexed2D (const std::vector<Vec2> &pts, std::vector<uint32_t> poly,
                               std::vector<std::array<uint32_t, 3>> &out_tris)
{
	if (poly.size () < 3u)
		return;
	std::sort (poly.begin (), poly.end (), [&pts] (uint32_t ia, uint32_t ib) {
		const Vec2 &a = pts[ia];
		const Vec2 &b = pts[ib];
		return (a.x != b.x) ? (a.x < b.x) : (a.y < b.y);
	});
	poly.erase (std::unique (poly.begin (), poly.end (), [&pts] (uint32_t ia, uint32_t ib) {
		return std::hypot (pts[ia].x - pts[ib].x, pts[ia].y - pts[ib].y) < 1e-3f;
	}), poly.end ());
	if (poly.size () < 3u)
		return;

	std::vector<uint32_t> h (2u * poly.size ());
	size_t                k = 0u;
	for (uint32_t idx : poly)
	{
		while (k >= 2u && Cross2 (pts[h[k - 2u]], pts[h[k - 1u]], pts[idx]) <= 0.0f)
			k--;
		h[k++] = idx;
	}
	const size_t t = k + 1u;
	for (size_t i = poly.size (); i > 0u; i--)
	{
		const uint32_t idx = poly[i - 1u];
		while (k >= t && Cross2 (pts[h[k - 2u]], pts[h[k - 1u]], pts[idx]) <= 0.0f)
			k--;
		h[k++] = idx;
	}
	if (k > 1u)
		k--;
	h.resize (k);
	for (size_t i = 1u; i + 1u < h.size (); i++)
		out_tris.push_back ({h[0], h[i], h[i + 1u]});
}

int FindNextChainEdge (const std::vector<std::pair<uint32_t, uint32_t>> &edges,
                       const std::unordered_map<uint32_t, std::vector<size_t>> &adj,
                       const std::vector<Vec3> &pts, const std::vector<uint8_t> &used, uint32_t cur)
{
	const auto it = adj.find (cur);
	if (it != adj.end ())
	{
		for (size_t ei : it->second)
		{
			if (!used[ei])
				return static_cast<int> (ei);
		}
	}

	int   best = -1;
	float best_d2 = 0.25f;
	for (size_t ei = 0u; ei < edges.size (); ei++)
	{
		if (used[ei])
			continue;
		const float d2 = LenSq3 (Sub3 (pts[edges[ei].first], pts[cur]));
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best = static_cast<int> (ei);
		}
	}
	return best;
}

void ChainDirectedIdLoops (const std::vector<std::pair<uint32_t, uint32_t>> &edges, const std::vector<Vec3> &pts,
                           std::vector<std::vector<uint32_t>> &out_loops)
{
	out_loops.clear ();
	if (edges.empty ())
		return;

	std::unordered_map<uint32_t, std::vector<size_t>> adj;
	for (size_t i = 0u; i < edges.size (); i++)
		adj[edges[i].first].push_back (i);

	std::vector<uint8_t> used (edges.size (), 0u);
	for (size_t si = 0u; si < edges.size (); si++)
	{
		if (used[si])
			continue;
		used[si] = 1u;
		const uint32_t        start = edges[si].first;
		uint32_t              cur = edges[si].second;
		std::vector<uint32_t> lp {start};
		if (cur != start)
			lp.push_back (cur);

		while (cur != start && lp.size () <= edges.size () + 2u)
		{
			const int next_e = FindNextChainEdge (edges, adj, pts, used, cur);
			if (next_e < 0)
				break;
			used[next_e] = 1u;
			cur = edges[next_e].second;
			if (cur == start || LenSq3 (Sub3 (pts[cur], pts[start])) < 0.0025f)
			{
				cur = start;
				break;
			}
			lp.push_back (cur);
		}
		if (lp.size () >= 3u && (cur == start || Len3 (Sub3 (pts[lp.back ()], pts[start])) <= 2.5f))
			out_loops.push_back (std::move (lp));
	}
}

int FindConvexEarIdx2D (const std::vector<Vec2> &pts, const std::vector<uint32_t> &poly)
{
	for (size_t i = 0u; i < poly.size (); i++)
	{
		const uint32_t ip = poly[(i + poly.size () - 1u) % poly.size ()];
		const uint32_t ic = poly[i];
		const uint32_t in = poly[(i + 1u) % poly.size ()];
		if (Cross2 (pts[ip], pts[ic], pts[in]) <= 1e-5f)
			continue;
		bool contains = false;
		for (size_t j = 0u; j < poly.size (); j++)
		{
			const uint32_t ij = poly[j];
			if (ij != ip && ij != ic && ij != in && PointInTri2D (pts[ij], pts[ip], pts[ic], pts[in]))
			{
				contains = true;
				break;
			}
		}
		if (!contains)
			return static_cast<int> (i);
	}
	return -1;
}

void EarClipIndexedPolygon2D (const std::vector<Vec2> &pts, std::vector<std::array<uint32_t, 3>> &out_tris)
{
	out_tris.clear ();
	if (pts.size () < 3u)
		return;

	double area2 = 0.0;
	for (size_t i = 0u; i < pts.size (); i++)
	{
		const Vec2 &p0 = pts[i];
		const Vec2 &p1 = pts[(i + 1u) % pts.size ()];
		area2 += static_cast<double> (p0.x) * p1.y - static_cast<double> (p1.x) * p0.y;
	}
	if (std::fabs (area2) < 0.05)
		return;

	std::vector<uint32_t> poly (pts.size ());
	for (size_t i = 0u; i < pts.size (); i++)
		poly[i] = static_cast<uint32_t> (i);
	if (area2 < 0.0)
		std::reverse (poly.begin (), poly.end ());

	int guard = static_cast<int> (poly.size ()) * 4 + 8;
	while (poly.size () >= 3u && guard-- > 0)
	{
		if (poly.size () == 3u)
		{
			out_tris.push_back ({poly[0], poly[1], poly[2]});
			return;
		}
		const int best = FindConvexEarIdx2D (pts, poly);
		if (best < 0)
		{
			BuildConvexHullIndexed2D (pts, poly, out_tris);
			return;
		}
		const size_t bi = static_cast<size_t> (best);
		const size_t ip = (bi + poly.size () - 1u) % poly.size ();
		const size_t in = (bi + 1u) % poly.size ();
		out_tris.push_back ({poly[ip], poly[bi], poly[in]});
		poly.erase (poly.begin () + static_cast<ptrdiff_t> (bi));
	}
}

void AppendCapTrisToSurface (qr_cut_surface_t &dst, const std::vector<qr_cut_vert_t> &v,
                             const std::vector<uint32_t> &idx)
{
	if (v.empty () || idx.empty ())
		return;
	const uint32_t old_v = dst.num_verts;
	const uint32_t old_i = dst.num_indices;
	void *nv = std::realloc (dst.verts, static_cast<size_t> (old_v + v.size ()) * sizeof (qr_cut_vert_t));
	if (!nv)
		return;
	dst.verts = static_cast<qr_cut_vert_t *> (nv);
	void *ni = std::realloc (dst.indices, static_cast<size_t> (old_i + idx.size ()) * sizeof (uint32_t));
	if (!ni)
		return;
	dst.indices = static_cast<uint32_t *> (ni);
	std::memcpy (dst.verts + old_v, v.data (), v.size () * sizeof (qr_cut_vert_t));
	for (size_t k = 0u; k < idx.size (); k++)
		dst.indices[old_i + k] = old_v + idx[k];
	dst.num_verts = old_v + static_cast<uint32_t> (v.size ());
	dst.num_indices = old_i + static_cast<uint32_t> (idx.size ());
}

Vec3 ComputeLoopNewellNormal (const std::vector<Vec3> &pts, Vec3 &out_centroid)
{
	Vec3 newell {};
	Vec3 sum {};
	for (size_t i = 0u; i < pts.size (); i++)
	{
		const Vec3 &p0 = pts[i];
		const Vec3 &p1 = pts[(i + 1u) % pts.size ()];
		sum = Add3 (sum, p0);
		newell.x += (p0.y - p1.y) * (p0.z + p1.z);
		newell.y += (p0.z - p1.z) * (p0.x + p1.x);
		newell.z += (p0.x - p1.x) * (p0.y + p1.y);
	}
	const float inv = !pts.empty () ? (1.0f / static_cast<float> (pts.size ())) : 1.0f;
	out_centroid = Scale3 (sum, inv);
	return newell;
}

struct CapEmitCfg
{
	Vec3              fallback_n;
	const float      *meat_uv_box;
	uint8_t           prox_bone;
	uint8_t           dist_bone;
	qr_cut_surface_t *prox_cap;
	qr_cut_surface_t *dist_cap;
};

void AppendOrientedCapSide (const std::vector<Vec3> &loop_pts, const std::vector<Vec2> &pts2d,
                            const std::vector<std::array<uint32_t, 3>> &tris_idx, const float uv_bounds[4],
                            const float meat_uv_box[4], const Vec3 &nrm, uint8_t bone_idx, bool flip_winding,
                            qr_cut_surface_t &dst_cap)
{
	const float                span_u = std::max (uv_bounds[1] - uv_bounds[0], 1e-3f);
	const float                span_v = std::max (uv_bounds[3] - uv_bounds[2], 1e-3f);
	std::vector<qr_cut_vert_t> cv;
	std::vector<uint32_t>      ci;
	cv.reserve (loop_pts.size ());
	ci.reserve (tris_idx.size () * 3u);

	for (size_t i = 0u; i < loop_pts.size (); i++)
	{
		const Vec2 &p2 = pts2d[i];
		const Vec2  uv {
            meat_uv_box[0] + ((p2.x - uv_bounds[0]) / span_u) * (meat_uv_box[2] - meat_uv_box[0]),
            meat_uv_box[1] + ((p2.y - uv_bounds[2]) / span_v) * (meat_uv_box[3] - meat_uv_box[1]),
        };
		cv.push_back (MakeRigidCapVert (loop_pts[i], nrm, uv, bone_idx));
	}
	for (const auto &t : tris_idx)
	{
		ci.push_back (t[0]);
		ci.push_back (flip_winding ? t[2] : t[1]);
		ci.push_back (flip_winding ? t[1] : t[2]);
	}
	AppendCapTrisToSurface (dst_cap, cv, ci);
}

void EmitCapForLoop3D (const std::vector<Vec3> &loop_pts, const CapEmitCfg &cfg)
{
	if (loop_pts.size () < 3u || (!cfg.prox_cap && !cfg.dist_cap))
		return;

	Vec3       centroid {};
	const Vec3 newell = ComputeLoopNewellNormal (loop_pts, centroid);
	if (Len3 (newell) < 0.05f)
		return;

	Vec3 cap_n = Norm3 (newell, cfg.fallback_n);
	if (Dot3 (cap_n, cfg.fallback_n) < 0.0f)
		cap_n = Scale3 (cap_n, -1.0f);

	Vec3 axis_t, axis_b;
	ComputeBasisFromNormal (cap_n, axis_t, axis_b);

	std::vector<Vec2> pts2d (loop_pts.size ());
	float             uv_bounds[4] {1e30f, -1e30f, 1e30f, -1e30f};
	for (size_t i = 0u; i < loop_pts.size (); i++)
	{
		const Vec3 rel = Sub3 (loop_pts[i], centroid);
		const Vec2 p2 {Dot3 (rel, axis_t), Dot3 (rel, axis_b)};
		pts2d[i] = p2;
		uv_bounds[0] = std::min (uv_bounds[0], p2.x);
		uv_bounds[1] = std::max (uv_bounds[1], p2.x);
		uv_bounds[2] = std::min (uv_bounds[2], p2.y);
		uv_bounds[3] = std::max (uv_bounds[3], p2.y);
	}

	std::vector<std::array<uint32_t, 3>> tris_idx;
	EarClipIndexedPolygon2D (pts2d, tris_idx);
	if (tris_idx.empty ())
		return;

	if (cfg.prox_cap)
		AppendOrientedCapSide (loop_pts, pts2d, tris_idx, uv_bounds, cfg.meat_uv_box, cap_n, cfg.prox_bone, false,
		                       *cfg.prox_cap);
	if (cfg.dist_cap)
		AppendOrientedCapSide (loop_pts, pts2d, tris_idx, uv_bounds, cfg.meat_uv_box, Scale3 (cap_n, -1.0f),
		                       cfg.dist_bone, true, *cfg.dist_cap);
}

void EmitMeatCapsFromCutField (const WeldedCutField &wf, const Vec3 &plane_n, const float meat_uv_box[4],
                               uint8_t prox_bone, uint8_t dist_bone, qr_cut_surface_t &prox_cap,
                               qr_cut_surface_t &dist_cap)
{
	std::vector<std::vector<uint32_t>> loops;
	ChainDirectedIdLoops (wf.dir_edges, wf.cross_pos, loops);
	const CapEmitCfg cfg {plane_n, meat_uv_box, prox_bone, dist_bone, &prox_cap, &dist_cap};
	for (const auto &lp : loops)
	{
		std::vector<Vec3> pts3;
		pts3.reserve (lp.size ());
		for (uint32_t cid : lp)
			pts3.push_back (wf.cross_pos[cid]);
		EmitCapForLoop3D (pts3, cfg);
	}
}

void AccumulatePieceHalfEdges (const qr_cut_surface_t &surf, std::vector<Vec3> &canon, WeldGridMap &grid,
                               std::unordered_map<uint64_t, uint32_t> &he_counts)
{
	if (!surf.verts || !surf.indices || surf.num_verts == 0u || surf.num_indices < 3u)
		return;
	std::vector<uint32_t> v2w (surf.num_verts, 0u);
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		const Vec3 p {surf.verts[v].skin.bind_pos[0], surf.verts[v].skin.bind_pos[1],
		              surf.verts[v].skin.bind_pos[2]};
		v2w[v] = WeldPosInGrid (p, 0.06f, canon, grid);
	}
	for (uint32_t i = 0u; i + 2u < surf.num_indices; i += 3u)
	{
		const uint32_t w[3] = {v2w[surf.indices[i]], v2w[surf.indices[i + 1u]], v2w[surf.indices[i + 2u]]};
		if (w[0] == w[1] || w[1] == w[2] || w[2] == w[0])
			continue;
		for (int k = 0; k < 3; k++)
		{
			const uint64_t key = (static_cast<uint64_t> (w[k]) << 32) | static_cast<uint64_t> (w[(k + 1) % 3]);
			he_counts[key]++;
		}
	}
}

struct OpenSealCfg
{
	Vec3        plane_pos;
	Vec3        plane_n;
	Vec3        outward_n;
	float       search_rad;
	const float *meat_uv_box;
	uint8_t     attach_bone;
};

void SealOpenPieceBoundaryLoops (const OpenSealCfg &cfg, qr_cut_piece_t &piece)
{
	std::vector<Vec3>                      canon;
	WeldGridMap                            grid;
	std::unordered_map<uint64_t, uint32_t> he_counts;

	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
		AccumulatePieceHalfEdges (piece.surfaces[s], canon, grid, he_counts);
	AccumulatePieceHalfEdges (piece.meat_cap, canon, grid, he_counts);

	std::vector<std::pair<uint32_t, uint32_t>> open_edges;
	for (const auto &kv : he_counts)
	{
		const uint32_t ua = static_cast<uint32_t> (kv.first >> 32);
		const uint32_t ub = static_cast<uint32_t> (kv.first & 0xFFFFFFFFull);
		const uint64_t rev = (static_cast<uint64_t> (ub) << 32) | static_cast<uint64_t> (ua);
		if (he_counts.find (rev) == he_counts.end ())
			open_edges.emplace_back (ua, ub);
	}
	if (open_edges.empty ())
		return;

	std::vector<std::vector<uint32_t>> loops;
	ChainDirectedIdLoops (open_edges, canon, loops);
	const CapEmitCfg emit_cfg {cfg.outward_n, cfg.meat_uv_box, cfg.attach_bone, 0u, &piece.meat_cap, nullptr};
	for (const auto &lp : loops)
	{
		std::vector<Vec3> pts3;
		pts3.reserve (lp.size ());
		float max_d = 0.0f;
		for (uint32_t wid : lp)
		{
			const Vec3 &p = canon[wid];
			max_d = std::max (max_d, std::fabs (Dot3 (Sub3 (p, cfg.plane_pos), cfg.plane_n)));
			pts3.push_back (p);
		}
		Vec3       c {};
		const Vec3 newell = ComputeLoopNewellNormal (pts3, c);
		const float area = 0.5f * Len3 (newell);
		const Vec3  hn = Norm3 (newell, cfg.outward_n);
		if (area >= 1.5f && Len3 (Sub3 (c, cfg.plane_pos)) <= cfg.search_rad && max_d <= cfg.search_rad &&
		    std::fabs (Dot3 (hn, cfg.outward_n)) >= 0.22f)
		{
			EmitCapForLoop3D (pts3, emit_cfg);
		}
	}
}

void CopySurface (const qr_cut_surface_t &src, qr_cut_surface_t &dst)
{
	dst = {};
	if (src.num_verts > 0u && src.verts)
	{
		dst.verts = static_cast<qr_cut_vert_t *> (std::malloc (src.num_verts * sizeof (qr_cut_vert_t)));
		if (dst.verts)
		{
			std::memcpy (dst.verts, src.verts, src.num_verts * sizeof (qr_cut_vert_t));
			dst.num_verts = src.num_verts;
		}
	}
	if (src.num_indices > 0u && src.indices)
	{
		dst.indices = static_cast<uint32_t *> (std::malloc (src.num_indices * sizeof (uint32_t)));
		if (dst.indices)
		{
			std::memcpy (dst.indices, src.indices, src.num_indices * sizeof (uint32_t));
			dst.num_indices = src.num_indices;
		}
	}
}

void CommitSurfBuild (const SurfBuild &sb, qr_cut_surface_t &dst)
{
	dst = {};
	if (sb.verts.empty () || sb.indices.empty ())
		return;
	dst.verts = static_cast<qr_cut_vert_t *> (std::malloc (sb.verts.size () * sizeof (qr_cut_vert_t)));
	dst.indices = static_cast<uint32_t *> (std::malloc (sb.indices.size () * sizeof (uint32_t)));
	if (!dst.verts || !dst.indices)
	{
		std::free (dst.verts);
		std::free (dst.indices);
		dst = {};
		return;
	}
	dst.num_verts = static_cast<uint32_t> (sb.verts.size ());
	dst.num_indices = static_cast<uint32_t> (sb.indices.size ());
	std::memcpy (dst.verts, sb.verts.data (), dst.num_verts * sizeof (qr_cut_vert_t));
	std::memcpy (dst.indices, sb.indices.data (), dst.num_indices * sizeof (uint32_t));
}

uint32_t CountPieceTriangles (const qr_cut_piece_t &p)
{
	uint32_t total = p.meat_cap.num_indices / 3u;
	for (uint32_t s = 0u; s < p.num_surfaces; s++)
		total += p.surfaces[s].num_indices / 3u;
	return total;
}

void AppendSampledPoints (const qr_cut_surface_t &surf, const float *mats12, uint32_t num_bones,
                          std::vector<Vec3> &out_pts)
{
	if (!surf.verts || surf.num_verts == 0u)
		return;
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		const qr_vert_skin_t &sk = surf.verts[v].skin;
		if (!mats12)
		{
			out_pts.push_back ({sk.bind_pos[0], sk.bind_pos[1], sk.bind_pos[2]});
			continue;
		}
		Vec3 acc {};
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			if (sk.weight[k] <= 0.0f)
				continue;
			const uint32_t b = std::min<uint32_t> (sk.bone_idx[k], num_bones - 1u);
			float          tmp[3] {};
			TransformPointMat12 (mats12 + static_cast<size_t> (b) * 12u, sk.bind_pos, tmp);
			acc.x += tmp[0] * sk.weight[k];
			acc.y += tmp[1] * sk.weight[k];
			acc.z += tmp[2] * sk.weight[k];
		}
		out_pts.push_back (acc);
	}
}

void InitEmptyPieceLike (const qr_cut_piece_t &src, uint64_t mask, int root_part, uint8_t root_bone,
                         qr_cut_piece_t &dst)
{
	dst = {};
	dst.num_surfaces = src.num_surfaces;
	if (dst.num_surfaces > 0u)
		dst.surfaces = static_cast<qr_cut_surface_t *> (std::calloc (dst.num_surfaces, sizeof (qr_cut_surface_t)));
	dst.part_mask = mask;
	dst.root_part = root_part;
	dst.root_bone = root_bone;
}

bool ComputeCutPlaneInBind (const qr_rig_t *rig, int target_part, Vec3 &out_pos, Vec3 &out_n)
{
	const qr_phys_part_t &pt = rig->parts[target_part];
	const qr_bone_t      &bn = rig->bones[pt.bone_index];
	float                 m12[12] {};
	QR_Rig_Mat34FromPosQuat (bn.bind_pos, bn.bind_quat, m12);
	float p[3] {}, n[3] {};
	TransformPointMat12 (m12, pt.cut_plane_pos_bone, p);
	TransformDirMat12 (m12, pt.cut_plane_normal_bone, n);
	out_pos = {p[0], p[1], p[2]};
	out_n = Norm3 ({n[0], n[1], n[2]}, {0.0f, 0.0f, 1.0f});
	return Len3 ({n[0], n[1], n[2]}) > 1e-4f;
}

void CopyInitialCutSurface (const qr_cut_mesh_in_t &in, const qr_cut_surf_in_t &sin, qr_cut_surface_t &sout)
{
	if (sin.num_verts == 0u || sin.num_indices == 0u || !sin.local_indices)
		return;
	sout.verts = static_cast<qr_cut_vert_t *> (std::malloc (sin.num_verts * sizeof (qr_cut_vert_t)));
	sout.indices = static_cast<uint32_t *> (std::malloc (sin.num_indices * sizeof (uint32_t)));
	if (!sout.verts || !sout.indices)
	{
		std::free (sout.verts);
		std::free (sout.indices);
		sout = {};
		return;
	}
	sout.num_verts = sin.num_verts;
	sout.num_indices = sin.num_indices;
	for (uint32_t v = 0u; v < sin.num_verts; v++)
	{
		const uint32_t gv = sin.first_vert + v;
		qr_cut_vert_t  cv {};
		cv.color = 0xFFFFFFFFu;
		if (in.template_verts && gv < in.num_template_verts)
		{
			cv.uv[0] = in.template_verts[gv].texCoord[0];
			cv.uv[1] = in.template_verts[gv].texCoord[1];
			cv.color = in.template_verts[gv].packedColor;
		}
		if (gv < in.rig->num_vbo_verts)
			cv.skin = in.rig->vert_skins[gv];
		else
			cv.skin.weight[0] = 1.0f;
		sout.verts[v] = cv;
	}
	std::memcpy (sout.indices, sin.local_indices, sin.num_indices * sizeof (uint32_t));
}

void SliceSinglePieceSurface (const CutPlaneCfg &cfg, const qr_cut_surface_t &ss, const std::vector<uint32_t> &v2w,
                              WeldedCutField &wf, qr_cut_surface_t &out_p, qr_cut_surface_t &out_d)
{
	if (!ss.verts || !ss.indices || ss.num_verts == 0u || ss.num_indices < 3u)
		return;
	SurfBuild pb, db;
	pb.src_remap.assign (ss.num_verts, -1);
	db.src_remap.assign (ss.num_verts, -1);
	SurfSliceCtx ctx {cfg, ss, v2w, wf, pb, db, {}};
	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t tri[3] = {ss.indices[i], ss.indices[i + 1u], ss.indices[i + 2u]};
		if (tri[0] < ss.num_verts && tri[1] < ss.num_verts && tri[2] < ss.num_verts)
			ClipFieldTriangle (ctx, tri);
	}
	CommitSurfBuild (pb, out_p);
	CommitSurfBuild (db, out_d);
}

std::vector<int> CollectSeverOrder (const qr_rig_t &rig)
{
	std::vector<int> cut_parts;
	for (uint32_t p = 1u; p < rig.num_parts; p++)
	{
		const qr_phys_part_t &pt = rig.parts[p];
		if (!pt.severable)
			continue;
		if (pt.parent_part < 0 || !rig.parts[pt.parent_part].severable)
			cut_parts.push_back (static_cast<int> (p));
	}
	for (uint32_t p = 1u; cut_parts.size () < 5u && p < rig.num_parts; p++)
	{
		if (rig.parts[p].severable &&
		    std::find (cut_parts.begin (), cut_parts.end (), static_cast<int> (p)) == cut_parts.end ())
			cut_parts.push_back (static_cast<int> (p));
	}
	return cut_parts;
}

bool StrContainsCI (const char *hay, const char *needle)
{
	if (!hay || !needle || !needle[0])
		return false;
	const size_t nlen = std::strlen (needle);
	for (; *hay != '\0'; hay++)
	{
		size_t k = 0u;
		while (k < nlen && std::tolower (static_cast<unsigned char> (hay[k])) ==
		                       std::tolower (static_cast<unsigned char> (needle[k])))
			k++;
		if (k == nlen)
			return true;
	}
	return false;
}

bool ContainsAnyKeywordCI (const char *name, const char *const *kws, size_t count)
{
	for (size_t i = 0u; i < count; i++)
	{
		if (StrContainsCI (name, kws[i]))
			return true;
	}
	return false;
}

bool IsFlashBoneName (const char *name)
{
	static const char *const kFlashKws[] = {"flame", "muzzle", "flash", "bolt_"};
	if (!name || !name[0] || StrContainsCI (name, "backweapon"))
		return false;
	return ContainsAnyKeywordCI (name, kFlashKws, sizeof (kFlashKws) / sizeof (kFlashKws[0]));
}

bool IsWeaponBoneName (const char *name)
{
	static const char *const kWeaponKws[] = {
		"gun",     "chainsaw", "sword",  "axe",    "hammer", "mallet", "mace",
		"spear",   "lance",    "halberd", "blaster", "rifle", "shotgun", "weapon",
	};
	if (!name || !name[0] || StrContainsCI (name, "backweapon") || IsFlashBoneName (name))
		return false;
	return ContainsAnyKeywordCI (name, kWeaponKws, sizeof (kWeaponKws) / sizeof (kWeaponKws[0]));
}

struct NamedWeaponBones
{
	std::vector<int>     wgroup;
	std::vector<uint8_t> root_bones;
	std::vector<bool>    is_flash;
};

void ClassifySpecialBones (const qr_rig_t &rig, NamedWeaponBones &out_nb)
{
	out_nb.wgroup.assign (rig.num_bones, -1);
	out_nb.is_flash.assign (rig.num_bones, false);
	out_nb.root_bones.clear ();

	for (uint32_t b = 0u; b < rig.num_bones; b++)
	{
		if (IsFlashBoneName (rig.bones[b].name))
			out_nb.is_flash[b] = true;
		else if (IsWeaponBoneName (rig.bones[b].name))
		{
			const int par = rig.bones[b].parent;
			if (par >= 0 && static_cast<uint32_t> (par) < rig.num_bones && out_nb.wgroup[par] >= 0)
				out_nb.wgroup[b] = out_nb.wgroup[par];
			else
			{
				out_nb.wgroup[b] = static_cast<int> (out_nb.root_bones.size ());
				out_nb.root_bones.push_back (static_cast<uint8_t> (b));
			}
		}
	}

	for (uint32_t pass = 0u; pass < 4u; pass++)
	{
		for (uint32_t b = 0u; b < rig.num_bones; b++)
		{
			const int par = rig.bones[b].parent;
			if (out_nb.wgroup[b] < 0 && !out_nb.is_flash[b] && rig.bones[b].phys_part < 0 &&
			    par >= 0 && static_cast<uint32_t> (par) < rig.num_bones && out_nb.wgroup[par] >= 0)
				out_nb.wgroup[b] = out_nb.wgroup[par];
		}
	}
}

uint32_t PushCopiedSurfaceVert (const qr_cut_surface_t &src, uint32_t src_v, SurfBuild &dst)
{
	if (dst.src_remap[src_v] >= 0)
		return static_cast<uint32_t> (dst.src_remap[src_v]);
	const uint32_t id = static_cast<uint32_t> (dst.verts.size ());
	dst.verts.push_back (src.verts[src_v]);
	dst.src_remap[src_v] = static_cast<int32_t> (id);
	return id;
}

void AppendTriToSurfBuild (const qr_cut_surface_t &src, const uint32_t tri[3], SurfBuild &dst)
{
	for (int k = 0; k < 3; k++)
		dst.indices.push_back (PushCopiedSurfaceVert (src, tri[k], dst));
}

float ComputeVertMaskWeightSum (const qr_vert_skin_t &skin, const std::vector<bool> &mask)
{
	float sum = 0.0f;
	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		if (skin.weight[k] > 0.0f && skin.bone_idx[k] < mask.size () && mask[skin.bone_idx[k]])
			sum += skin.weight[k];
	}
	return sum;
}

float ComputeTriGroupWeight (const qr_cut_surface_t &src, const uint32_t tri[3], const std::vector<int> &wgroup,
                             int group_id)
{
	float total = 0.0f;
	for (int k = 0; k < 3; k++)
	{
		const qr_vert_skin_t &sk = src.verts[tri[k]].skin;
		for (int w = 0; w < static_cast<int> (QR_RIG_MAX_WEIGHTS); w++)
		{
			if (sk.weight[w] > 0.0f && sk.bone_idx[w] < wgroup.size () && wgroup[sk.bone_idx[w]] == group_id)
				total += sk.weight[w];
		}
	}
	return total / 3.0f;
}

int ClassifyNamedTriTarget (const qr_cut_surface_t &src, const uint32_t tri[3], const NamedWeaponBones &nb)
{
	const int num_groups = static_cast<int> (nb.root_bones.size ());
	float     fw = 0.0f;
	for (int k = 0; k < 3; k++)
		fw += ComputeVertMaskWeightSum (src.verts[tri[k]].skin, nb.is_flash);
	if (fw >= 1.5f)
		return -2; /* drop flash */

	int   best_g = -1;
	float best_w = 0.5f;
	for (int g = 0; g < num_groups; g++)
	{
		const float gw = ComputeTriGroupWeight (src, tri, nb.wgroup, g);
		if (gw >= best_w)
		{
			best_w = gw;
			best_g = g;
		}
	}
	return best_g;
}

void FinalizeExtractedWeaponPiece (const qr_rig_t *rig, uint8_t root_bone, std::vector<SurfBuild> &builds,
                                   const qr_cut_piece_t &tmpl, qr_cut_piece_t &out_piece)
{
	InitEmptyPieceLike (tmpl, 0ull, -1, root_bone, out_piece);
	for (uint32_t s = 0u; s < out_piece.num_surfaces && s < builds.size (); s++)
		CommitSurfBuild (builds[s], out_piece.surfaces[s]);
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, &out_piece);
}

int ApplyExtractedBodyAndWeapons (const qr_rig_t *rig, qr_cut_piece_t *io_body, std::vector<SurfBuild> &body_builds,
                                  std::vector<std::vector<SurfBuild>> &weap_builds,
                                  const std::vector<uint8_t> &root_bones, qr_cut_piece_t *out_weapons,
                                  uint32_t max_weapons)
{
	for (uint32_t s = 0u; s < io_body->num_surfaces; s++)
	{
		std::free (io_body->surfaces[s].verts);
		std::free (io_body->surfaces[s].indices);
		CommitSurfBuild (body_builds[s], io_body->surfaces[s]);
	}
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, io_body);

	uint32_t count = 0u;
	for (size_t g = 0u; g < root_bones.size () && count < max_weapons; g++)
	{
		uint32_t tris = 0u;
		for (const auto &sb : weap_builds[g])
			tris += static_cast<uint32_t> (sb.indices.size ()) / 3u;
		if (tris > 0u)
			FinalizeExtractedWeaponPiece (rig, root_bones[g], weap_builds[g], *io_body, out_weapons[count++]);
	}
	return static_cast<int> (count);
}

bool RouteSurfaceTrisNamed (const qr_cut_surface_t &ss, uint32_t s_idx, const NamedWeaponBones &nb,
                            SurfBuild &body_sb, std::vector<std::vector<SurfBuild>> &weap_builds)
{
	if (!ss.verts || !ss.indices || ss.num_verts == 0u)
		return false;
	bool modified = false;
	body_sb.src_remap.assign (ss.num_verts, -1);
	for (auto &wb : weap_builds)
		wb[s_idx].src_remap.assign (ss.num_verts, -1);

	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t tri[3] = {ss.indices[i], ss.indices[i + 1u], ss.indices[i + 2u]};
		if (tri[0] >= ss.num_verts || tri[1] >= ss.num_verts || tri[2] >= ss.num_verts)
			continue;
		const int target = ClassifyNamedTriTarget (ss, tri, nb);
		if (target == -2)
			modified = true;
		else if (target >= 0)
		{
			AppendTriToSurfBuild (ss, tri, weap_builds[static_cast<size_t> (target)][s_idx]);
			modified = true;
		}
		else
			AppendTriToSurfBuild (ss, tri, body_sb);
	}
	return modified;
}

int ExtractNamedWeaponPieces (const qr_rig_t *rig, const NamedWeaponBones &nb, qr_cut_piece_t *io_body,
                              qr_cut_piece_t *out_weapons, uint32_t max_weapons, int *out_modified)
{
	const int                         num_g = static_cast<int> (nb.root_bones.size ());
	std::vector<SurfBuild>            body_builds (io_body->num_surfaces);
	std::vector<std::vector<SurfBuild>> weap_builds (static_cast<size_t> (num_g),
	                                                 std::vector<SurfBuild> (io_body->num_surfaces));
	bool                              modified = false;

	for (uint32_t s = 0u; s < io_body->num_surfaces; s++)
		modified |= RouteSurfaceTrisNamed (io_body->surfaces[s], s, nb, body_builds[s], weap_builds);

	if (!modified)
		return 0;
	*out_modified = 1;
	return ApplyExtractedBodyAndWeapons (rig, io_body, body_builds, weap_builds, nb.root_bones, out_weapons,
	                                     max_weapons);
}

struct CompStats
{
	uint32_t              root_w = 0u;
	uint32_t              vert_count = 0u;
	uint32_t              tri_count = 0u;
	Vec3                  min_p {1e30f, 1e30f, 1e30f};
	Vec3                  max_p {-1e30f, -1e30f, -1e30f};
	Vec3                  centroid {};
	float                 max_span = 0.0f;
	std::array<double, 128> bone_weights {};
	int                   action = 0; /* 0 = keep, 1 = drop internal flash, 2 = extract weapon */
	int                   extract_idx = -1;
	uint8_t               dom_bone = 0u;
};

uint32_t UfFind (std::vector<uint32_t> &parent, uint32_t x)
{
	while (parent[x] != x)
	{
		parent[x] = parent[parent[x]];
		x = parent[x];
	}
	return x;
}

void UfUnion (std::vector<uint32_t> &parent, uint32_t a, uint32_t b)
{
	const uint32_t ra = UfFind (parent, a);
	const uint32_t rb = UfFind (parent, b);
	if (ra != rb)
		parent[rb] = ra;
}

void BuildPieceComponentStats (const qr_cut_piece_t &body, std::vector<Vec3> &out_canon,
                               std::vector<std::vector<uint32_t>> &out_v2w, std::vector<uint32_t> &out_parent,
                               std::vector<CompStats> &out_comps, std::unordered_map<uint32_t, size_t> &out_root_to_comp)
{
	WeldGridMap grid;
	out_v2w.resize (body.num_surfaces);
	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = body.surfaces[s];
		out_v2w[s].resize (ss.num_verts, 0u);
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			const Vec3 p {ss.verts[v].skin.bind_pos[0], ss.verts[v].skin.bind_pos[1],
			              ss.verts[v].skin.bind_pos[2]};
			out_v2w[s][v] = WeldPosInGrid (p, 0.08f, out_canon, grid);
		}
	}

	out_parent.resize (out_canon.size ());
	for (size_t i = 0u; i < out_parent.size (); i++)
		out_parent[i] = static_cast<uint32_t> (i);

	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = body.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t wa = out_v2w[s][ss.indices[i]];
			const uint32_t wb = out_v2w[s][ss.indices[i + 1u]];
			const uint32_t wc = out_v2w[s][ss.indices[i + 2u]];
			UfUnion (out_parent, wa, wb);
			UfUnion (out_parent, wa, wc);
		}
	}

	std::vector<Vec3> sums;
	for (size_t w = 0u; w < out_canon.size (); w++)
	{
		const uint32_t r = UfFind (out_parent, static_cast<uint32_t> (w));
		auto           it = out_root_to_comp.find (r);
		if (it == out_root_to_comp.end ())
		{
			const size_t ci = out_comps.size ();
			out_root_to_comp[r] = ci;
			CompStats cs {};
			cs.root_w = r;
			out_comps.push_back (cs);
			sums.push_back ({});
		}
		CompStats &cs = out_comps[out_root_to_comp[r]];
		const Vec3 &p = out_canon[w];
		cs.vert_count++;
		cs.min_p.x = std::min (cs.min_p.x, p.x);
		cs.min_p.y = std::min (cs.min_p.y, p.y);
		cs.min_p.z = std::min (cs.min_p.z, p.z);
		cs.max_p.x = std::max (cs.max_p.x, p.x);
		cs.max_p.y = std::max (cs.max_p.y, p.y);
		cs.max_p.z = std::max (cs.max_p.z, p.z);
		sums[out_root_to_comp[r]] = Add3 (sums[out_root_to_comp[r]], p);
	}

	for (size_t ci = 0u; ci < out_comps.size (); ci++)
	{
		CompStats &cs = out_comps[ci];
		const float inv = (cs.vert_count > 0u) ? (1.0f / static_cast<float> (cs.vert_count)) : 1.0f;
		cs.centroid = Scale3 (sums[ci], inv);
		cs.max_span = std::max ({cs.max_p.x - cs.min_p.x, cs.max_p.y - cs.min_p.y, cs.max_p.z - cs.min_p.z});
	}
}

bool IsDomBoneSeverableExclusive (const qr_rig_t *rig, const CompStats &cs, const CompStats &main_cs)
{
	if (!rig || cs.dom_bone >= rig->num_bones)
		return false;
	const int16_t pp = rig->bones[cs.dom_bone].phys_part;
	const bool    is_sev = (pp >= 0 && static_cast<uint32_t> (pp) < rig->num_parts && rig->parts[pp].severable != 0u);
	return is_sev && main_cs.bone_weights[cs.dom_bone] < 1.0;
}

bool ShouldDropInternalFlashComp (const CompStats &cs, const CompStats &main_cs)
{
	const float radial_xy = std::hypot (cs.centroid.x - main_cs.centroid.x, cs.centroid.y - main_cs.centroid.y);
	return cs.vert_count <= 16u && cs.max_span < 4.5f && radial_xy < 8.0f;
}

bool ShouldExtractWeaponPropComp (const qr_rig_t *rig, const CompStats &cs, const CompStats &main_cs,
                                  uint32_t total_welded)
{
	if (IsDomBoneSeverableExclusive (rig, cs, main_cs))
		return false;
	const float dy = cs.centroid.y - main_cs.centroid.y;
	return cs.vert_count >= 15u && cs.vert_count * 2u < total_welded && cs.max_span >= 14.5f &&
	       (dy <= -8.0f || dy >= 4.0f);
}

struct PieceCompMesh
{
	const qr_rig_t                       *rig;
	const qr_cut_piece_t                 *body;
	std::vector<std::vector<uint32_t>>    v2w;
	std::vector<uint32_t>                 parent;
	std::unordered_map<uint32_t, size_t>  root_to_comp;
};

void ClassifyDisconnectedProps (PieceCompMesh &pcm, uint32_t total_welded, std::vector<CompStats> &comps,
                                int &out_num_extract)
{
	const qr_cut_piece_t &body = *pcm.body;
	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = body.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t v0 = ss.indices[i];
			if (v0 >= ss.num_verts)
				continue;
			const uint32_t ci = static_cast<uint32_t> (pcm.root_to_comp.at (UfFind (pcm.parent, pcm.v2w[s][v0])));
			comps[ci].tri_count++;
			for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
			{
				const qr_vert_skin_t &sk = ss.verts[v0].skin;
				if (sk.weight[k] > 0.0f && sk.bone_idx[k] < 128u)
					comps[ci].bone_weights[sk.bone_idx[k]] += sk.weight[k];
			}
		}
	}

	size_t main_ci = 0u;
	for (size_t ci = 1u; ci < comps.size (); ci++)
	{
		if (comps[ci].tri_count > comps[main_ci].tri_count)
			main_ci = ci;
	}

	const CompStats &main_cs = comps[main_ci];
	out_num_extract = 0;
	for (size_t ci = 0u; ci < comps.size (); ci++)
	{
		CompStats &cs = comps[ci];
		double     best_bw = -1.0;
		for (uint32_t b = 0u; b < 128u; b++)
		{
			if (cs.bone_weights[b] > best_bw)
			{
				best_bw = cs.bone_weights[b];
				cs.dom_bone = static_cast<uint8_t> (b);
			}
		}
		if (ci == main_ci)
			continue;
		if (ShouldDropInternalFlashComp (cs, main_cs))
			cs.action = 1;
		else if (ShouldExtractWeaponPropComp (pcm.rig, cs, main_cs, total_welded))
		{
			cs.action = 2;
			cs.extract_idx = out_num_extract++;
		}
	}
}

void RouteSurfaceTrisComps (PieceCompMesh &pcm, const std::vector<CompStats> &comps, uint32_t s_idx,
                             SurfBuild &body_sb, std::vector<std::vector<SurfBuild>> &weap_builds)
{
	const qr_cut_surface_t &ss = pcm.body->surfaces[s_idx];
	if (!ss.verts || !ss.indices || ss.num_verts == 0u)
		return;
	body_sb.src_remap.assign (ss.num_verts, -1);
	for (auto &wb : weap_builds)
		wb[s_idx].src_remap.assign (ss.num_verts, -1);

	for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
	{
		const uint32_t tri[3] = {ss.indices[i], ss.indices[i + 1u], ss.indices[i + 2u]};
		if (tri[0] >= ss.num_verts || tri[1] >= ss.num_verts || tri[2] >= ss.num_verts)
			continue;
		const size_t     ci = pcm.root_to_comp.at (UfFind (pcm.parent, pcm.v2w[s_idx][tri[0]]));
		const CompStats &cs = comps[ci];
		if (cs.action == 0)
			AppendTriToSurfBuild (ss, tri, body_sb);
		else if (cs.action == 2 && cs.extract_idx >= 0)
			AppendTriToSurfBuild (ss, tri, weap_builds[static_cast<size_t> (cs.extract_idx)][s_idx]);
	}
}

int ExtractDisconnectedPropPieces (const qr_rig_t *rig, qr_cut_piece_t *io_body, qr_cut_piece_t *out_weapons,
                                   uint32_t max_weapons, int *out_modified)
{
	std::vector<Vec3>      canon;
	std::vector<CompStats> comps;
	PieceCompMesh          pcm {rig, io_body, {}, {}, {}};

	BuildPieceComponentStats (*io_body, canon, pcm.v2w, pcm.parent, comps, pcm.root_to_comp);
	if (comps.size () <= 1u)
		return 0;

	int num_extract = 0;
	ClassifyDisconnectedProps (pcm, static_cast<uint32_t> (canon.size ()), comps, num_extract);

	const bool any_mod = std::any_of (comps.begin (), comps.end (), [] (const CompStats &c) { return c.action != 0; });
	if (!any_mod)
		return 0;

	*out_modified = 1;
	std::vector<SurfBuild>              body_builds (io_body->num_surfaces);
	std::vector<std::vector<SurfBuild>> weap_builds (static_cast<size_t> (num_extract),
	                                                 std::vector<SurfBuild> (io_body->num_surfaces));
	std::vector<uint8_t>                extract_bones (static_cast<size_t> (num_extract), 0u);
	for (const CompStats &cs : comps)
	{
		if (cs.action == 2 && cs.extract_idx >= 0)
			extract_bones[static_cast<size_t> (cs.extract_idx)] = cs.dom_bone;
	}
	for (uint32_t s = 0u; s < io_body->num_surfaces; s++)
		RouteSurfaceTrisComps (pcm, comps, s, body_builds[s], weap_builds);

	return ApplyExtractedBodyAndWeapons (rig, io_body, body_builds, weap_builds, extract_bones, out_weapons,
	                                     max_weapons);
}

void CopyPieceFull (const qr_cut_piece_t &src, qr_cut_piece_t &dst)
{
	InitEmptyPieceLike (src, src.part_mask, src.root_part, src.root_bone, dst);
	for (uint32_t s = 0u; s < src.num_surfaces; s++)
		CopySurface (src.surfaces[s], dst.surfaces[s]);
	CopySurface (src.meat_cap, dst.meat_cap);
	dst.bind_com_qu[0] = src.bind_com_qu[0];
	dst.bind_com_qu[1] = src.bind_com_qu[1];
	dst.bind_com_qu[2] = src.bind_com_qu[2];
	dst.half_extents_qu[0] = src.half_extents_qu[0];
	dst.half_extents_qu[1] = src.half_extents_qu[1];
	dst.half_extents_qu[2] = src.half_extents_qu[2];
	dst.num_hull_pts = src.num_hull_pts;
	if (src.num_hull_pts > 0u)
		std::memcpy (dst.hull_pts_local_qu, src.hull_pts_local_qu, sizeof (dst.hull_pts_local_qu));
}

} // namespace

int QR_MeshCut_BuildInitialPiece (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_piece)
{
	if (!in || !out_piece || !in->rig || !in->surfaces || in->num_surfaces == 0u || !in->rig->vert_skins)
		return 0;

	*out_piece = {};
	out_piece->surfaces = static_cast<qr_cut_surface_t *> (std::calloc (in->num_surfaces, sizeof (qr_cut_surface_t)));
	if (!out_piece->surfaces)
		return 0;
	out_piece->num_surfaces = in->num_surfaces;
	out_piece->root_part = 0;
	out_piece->root_bone = (in->rig->num_parts > 0u) ? in->rig->parts[0].bone_index : 0u;
	out_piece->part_mask = (in->rig->num_parts >= 64u) ? ~0ull : ((1ull << in->rig->num_parts) - 1ull);

	for (uint32_t s = 0u; s < in->num_surfaces; s++)
		CopyInitialCutSurface (*in, in->surfaces[s], out_piece->surfaces[s]);
	QR_MeshCut_FinalizePieceBounds (in->rig, nullptr, out_piece);
	return 1;
}

int QR_MeshCut_SeverPieceByPart (const qr_rig_t *rig, const qr_cut_piece_t *src_piece, int target_part,
                                 const float meat_uv_box[4], qr_cut_piece_t *out_proximal,
                                 qr_cut_piece_t *out_distal)
{
	if (!rig || !src_piece || !out_proximal || !out_distal || target_part <= 0 ||
	    static_cast<uint32_t> (target_part) >= rig->num_parts)
		return 0;

	const qr_phys_part_t &pt = rig->parts[target_part];
	const uint8_t         prox_bone =
	    (pt.parent_part >= 0 && static_cast<uint32_t> (pt.parent_part) < rig->num_parts)
	        ? rig->parts[pt.parent_part].bone_index
	        : rig->parts[0].bone_index;

	Vec3 plane_pos, plane_n;
	if (!ComputeCutPlaneInBind (rig, target_part, plane_pos, plane_n))
		return 0;

	InitEmptyPieceLike (*src_piece, src_piece->part_mask & ~pt.subtree_part_mask, src_piece->root_part,
	                    src_piece->root_bone, *out_proximal);
	InitEmptyPieceLike (*src_piece, src_piece->part_mask & pt.subtree_part_mask, target_part, pt.bone_index,
	                    *out_distal);
	CopySurface (src_piece->meat_cap, out_proximal->meat_cap);

	const CutPlaneCfg cfg {rig, plane_pos, plane_n, pt.subtree_part_mask, prox_bone, pt.bone_index};
	WeldedCutField    wf;
	BuildWeldedCutField (cfg, *src_piece, wf);
	for (uint32_t s = 0u; s < src_piece->num_surfaces; s++)
		SliceSinglePieceSurface (cfg, src_piece->surfaces[s], wf.surf_v2w[s], wf, out_proximal->surfaces[s],
		                         out_distal->surfaces[s]);

	static const float kDefaultBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const float       *uv_box = meat_uv_box ? meat_uv_box : kDefaultBox;
	EmitMeatCapsFromCutField (wf, plane_n, uv_box, prox_bone, pt.bone_index, out_proximal->meat_cap,
	                          out_distal->meat_cap);

	const float search_rad = std::clamp (2.8f * pt.radius, 14.0f, 26.0f);
	const OpenSealCfg prox_seal {plane_pos, plane_n, plane_n, search_rad, uv_box, prox_bone};
	const OpenSealCfg dist_seal {plane_pos, plane_n, Scale3 (plane_n, -1.0f), search_rad, uv_box, pt.bone_index};
	SealOpenPieceBoundaryLoops (prox_seal, *out_proximal);
	SealOpenPieceBoundaryLoops (dist_seal, *out_distal);

	QR_MeshCut_FinalizePieceBounds (rig, nullptr, out_proximal);
	QR_MeshCut_FinalizePieceBounds (rig, nullptr, out_distal);
	return (CountPieceTriangles (*out_proximal) > 0u && CountPieceTriangles (*out_distal) > 0u) ? 1 : 0;
}

int QR_MeshCut_SeverLimb (const qr_cut_mesh_in_t *in, int target_part, qr_cut_piece_t *out_body,
                          qr_cut_piece_t *out_limb)
{
	qr_cut_piece_t init {};
	if (!QR_MeshCut_BuildInitialPiece (in, &init))
		return 0;
	const int ok = QR_MeshCut_SeverPieceByPart (in->rig, &init, target_part, in->meat_uv_box, out_body, out_limb);
	QR_MeshCut_FreePiece (&init);
	return ok;
}

int QR_MeshCut_ExtractDetachedWeapons (const qr_rig_t *rig, qr_cut_piece_t *io_body, qr_cut_piece_t *out_weapons,
                                       uint32_t max_weapons, int *out_body_modified)
{
	if (out_body_modified)
		*out_body_modified = 0;
	if (!rig || !io_body || !out_weapons || max_weapons == 0u || io_body->num_surfaces == 0u)
		return 0;

	NamedWeaponBones nb {};
	ClassifySpecialBones (*rig, nb);

	const bool any_flash = std::any_of (nb.is_flash.begin (), nb.is_flash.end (), [] (bool f) { return f; });
	int        dummy_mod = 0;
	int       *mod_ptr = out_body_modified ? out_body_modified : &dummy_mod;
	if (!nb.root_bones.empty () || any_flash)
		return ExtractNamedWeaponPieces (rig, nb, io_body, out_weapons, max_weapons, mod_ptr);

	return ExtractDisconnectedPropPieces (rig, io_body, out_weapons, max_weapons, mod_ptr);
}

int QR_MeshCut_DismemberPiece (const qr_rig_t *rig, const qr_cut_piece_t *src_torso, const float meat_uv_box[4],
                               qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	if (!rig || !src_torso || !out_pieces || max_pieces == 0u)
		return 0;

	qr_cut_piece_t torso {};
	CopyPieceFull (*src_torso, torso);

	const std::vector<int> cut_parts = CollectSeverOrder (*rig);
	uint32_t               count = 0u;
	for (int p : cut_parts)
	{
		if (count + 2u > max_pieces)
			break;
		qr_cut_piece_t next_torso {}, limb {};
		if (QR_MeshCut_SeverPieceByPart (rig, &torso, p, meat_uv_box, &next_torso, &limb))
		{
			out_pieces[count++] = limb;
			QR_MeshCut_FreePiece (&torso);
			torso = next_torso;
		}
		else
		{
			QR_MeshCut_FreePiece (&next_torso);
			QR_MeshCut_FreePiece (&limb);
		}
	}
	if (CountPieceTriangles (torso) > 0u && count < max_pieces)
		out_pieces[count++] = torso;
	else
		QR_MeshCut_FreePiece (&torso);
	return static_cast<int> (count);
}

int QR_MeshCut_DismemberFullBody (const qr_cut_mesh_in_t *in, qr_cut_piece_t *out_pieces, uint32_t max_pieces)
{
	if (!in || !in->rig || !out_pieces || max_pieces == 0u)
		return 0;

	qr_cut_piece_t torso {};
	if (!QR_MeshCut_BuildInitialPiece (in, &torso))
		return 0;
	const int count = QR_MeshCut_DismemberPiece (in->rig, &torso, in->meat_uv_box, out_pieces, max_pieces);
	QR_MeshCut_FreePiece (&torso);
	return count;
}

void QR_MeshCut_FinalizePieceBounds (const qr_rig_t *rig, const float *bone_world_mats12, qr_cut_piece_t *piece)
{
	if (!piece || !rig)
		return;
	std::vector<Vec3> pts;
	for (uint32_t s = 0u; s < piece->num_surfaces; s++)
		AppendSampledPoints (piece->surfaces[s], bone_world_mats12, rig->num_bones, pts);
	AppendSampledPoints (piece->meat_cap, bone_world_mats12, rig->num_bones, pts);
	if (pts.empty ())
		return;

	Vec3 minp {1e30f, 1e30f, 1e30f}, maxp {-1e30f, -1e30f, -1e30f};
	Vec3 sum {};
	for (const Vec3 &p : pts)
	{
		sum = Add3 (sum, p);
		minp.x = std::min (minp.x, p.x);
		minp.y = std::min (minp.y, p.y);
		minp.z = std::min (minp.z, p.z);
		maxp.x = std::max (maxp.x, p.x);
		maxp.y = std::max (maxp.y, p.y);
		maxp.z = std::max (maxp.z, p.z);
	}
	const float inv = 1.0f / static_cast<float> (pts.size ());
	const Vec3  com {sum.x * inv, sum.y * inv, sum.z * inv};
	piece->bind_com_qu[0] = com.x;
	piece->bind_com_qu[1] = com.y;
	piece->bind_com_qu[2] = com.z;
	piece->half_extents_qu[0] = std::max (2.0f, 0.5f * (maxp.x - minp.x));
	piece->half_extents_qu[1] = std::max (2.0f, 0.5f * (maxp.y - minp.y));
	piece->half_extents_qu[2] = std::max (2.0f, 0.5f * (maxp.z - minp.z));

	const size_t step = std::max<size_t> (1u, pts.size () / QR_CUT_MAX_HULL_POINTS);
	piece->num_hull_pts = 0u;
	for (size_t i = 0u; i < pts.size () && piece->num_hull_pts < QR_CUT_MAX_HULL_POINTS; i += step)
	{
		const uint32_t k = piece->num_hull_pts++;
		piece->hull_pts_local_qu[k * 3u + 0u] = pts[i].x - com.x;
		piece->hull_pts_local_qu[k * 3u + 1u] = pts[i].y - com.y;
		piece->hull_pts_local_qu[k * 3u + 2u] = pts[i].z - com.z;
	}
}

void QR_MeshCut_EvalSurface (const qr_cut_surface_t *surf, const float *bone_world_mats12, uint32_t num_bones,
                             const float *inv_root_mat12, QrVertex *out_verts)
{
	if (!surf || !out_verts || !bone_world_mats12 || num_bones == 0u)
		return;
	for (uint32_t v = 0u; v < surf->num_verts; v++)
	{
		const qr_cut_vert_t  &src = surf->verts[v];
		const qr_vert_skin_t &sk = src.skin;
		float                 wp[3] {}, wn[3] {};
		for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
		{
			const float w = sk.weight[k];
			if (w <= 0.0f)
				continue;
			const uint32_t b = std::min<uint32_t> (sk.bone_idx[k], num_bones - 1u);
			const float   *m = bone_world_mats12 + static_cast<size_t> (b) * 12u;
			float          tp[3] {}, tn[3] {};
			TransformPointMat12 (m, sk.bind_pos, tp);
			TransformDirMat12 (m, sk.bind_normal, tn);
			for (int a = 0; a < 3; a++)
			{
				wp[a] += tp[a] * w;
				wn[a] += tn[a] * w;
			}
		}

		float lp[3] {wp[0], wp[1], wp[2]}, ln[3] {wn[0], wn[1], wn[2]};
		if (inv_root_mat12)
		{
			TransformPointMat12 (inv_root_mat12, wp, lp);
			TransformDirMat12 (inv_root_mat12, wn, ln);
		}
		const Vec3 nrm = Norm3 ({ln[0], ln[1], ln[2]}, {0.0f, 0.0f, 1.0f});
		QrVertex  &dst = out_verts[v];
		dst.position[0] = lp[0];
		dst.position[1] = lp[1];
		dst.position[2] = lp[2];
		dst.normal[0] = nrm.x;
		dst.normal[1] = nrm.y;
		dst.normal[2] = nrm.z;
		dst.texCoord[0] = src.uv[0];
		dst.texCoord[1] = src.uv[1];
		dst.packedColor = src.color;
		dst.cluster = 0;
		dst.lightStyles = 0u;
	}
}

void QR_MeshCut_FreePiece (qr_cut_piece_t *piece)
{
	if (!piece)
		return;
	if (piece->surfaces)
	{
		for (uint32_t s = 0u; s < piece->num_surfaces; s++)
		{
			std::free (piece->surfaces[s].verts);
			std::free (piece->surfaces[s].indices);
		}
		std::free (piece->surfaces);
	}
	std::free (piece->meat_cap.verts);
	std::free (piece->meat_cap.indices);
	*piece = {};
}

void QR_MeshCut_FreePieces (qr_cut_piece_t *pieces, uint32_t count)
{
	if (!pieces)
		return;
	for (uint32_t i = 0u; i < count; i++)
		QR_MeshCut_FreePiece (&pieces[i]);
}
