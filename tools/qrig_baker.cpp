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

#include "qr_monster_rules.h"
#include "qr_rig.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{

namespace fs = std::filesystem;

constexpr uint32_t kMdlIdent = 0x4F504449u; // 'IDPO'
constexpr uint32_t kMdlVersion = 6u;
constexpr uint32_t kMd3Ident = 0x33504449u; // 'IDP3'
constexpr uint32_t kMd3Version = 15u;
constexpr float    kMd3Scale = 1.0f / 64.0f;

int32_t ReadI32 (const uint8_t *p)
{
	int32_t v = 0;
	std::memcpy (&v, p, sizeof (v));
	return v;
}

uint32_t ReadU32 (const uint8_t *p)
{
	uint32_t v = 0u;
	std::memcpy (&v, p, sizeof (v));
	return v;
}

int16_t ReadI16 (const uint8_t *p)
{
	int16_t v = 0;
	std::memcpy (&v, p, sizeof (v));
	return v;
}

float ReadF32 (const uint8_t *p)
{
	float v = 0.0f;
	std::memcpy (&v, p, sizeof (v));
	return v;
}

struct Vec3
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;

	Vec3 operator+ (const Vec3 &r) const { return {x + r.x, y + r.y, z + r.z}; }
	Vec3 operator- (const Vec3 &r) const { return {x - r.x, y - r.y, z - r.z}; }
	Vec3 operator* (float s) const { return {x * s, y * s, z * s}; }
};

float Dot (const Vec3 &a, const Vec3 &b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

float LenSq (const Vec3 &a)
{
	return Dot (a, a);
}

struct Quat
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 1.0f;
};

struct RigidSE3
{
	float mat[12] {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};

Vec3 TransformPoint (const RigidSE3 &tf, const Vec3 &p)
{
	return {
		tf.mat[0] * p.x + tf.mat[1] * p.y + tf.mat[2] * p.z + tf.mat[3],
		tf.mat[4] * p.x + tf.mat[5] * p.y + tf.mat[6] * p.z + tf.mat[7],
		tf.mat[8] * p.x + tf.mat[9] * p.y + tf.mat[10] * p.z + tf.mat[11],
	};
}

RigidSE3 ComposeFromRotTrans (const float r9[9], const Vec3 &t)
{
	RigidSE3 out;
	out.mat[0] = r9[0];
	out.mat[1] = r9[1];
	out.mat[2] = r9[2];
	out.mat[3] = t.x;
	out.mat[4] = r9[3];
	out.mat[5] = r9[4];
	out.mat[6] = r9[5];
	out.mat[7] = t.y;
	out.mat[8] = r9[6];
	out.mat[9] = r9[7];
	out.mat[10] = r9[8];
	out.mat[11] = t.z;
	return out;
}

void QuatToRot3x3 (const Quat &q, float r9[9])
{
	const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
	const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
	const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

	r9[0] = 1.0f - 2.0f * (yy + zz);
	r9[1] = 2.0f * (xy - wz);
	r9[2] = 2.0f * (xz + wy);
	r9[3] = 2.0f * (xy + wz);
	r9[4] = 1.0f - 2.0f * (xx + zz);
	r9[5] = 2.0f * (yz - wx);
	r9[6] = 2.0f * (xz - wy);
	r9[7] = 2.0f * (yz + wx);
	r9[8] = 1.0f - 2.0f * (xx + yy);
}

void JacobiMaxEig4x4 (double a[4][4], double v[4][4])
{
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			v[r][c] = (r == c) ? 1.0 : 0.0;

	for (int sweep = 0; sweep < 20; sweep++)
	{
		for (int p = 0; p < 3; p++)
		{
			for (int q = p + 1; q < 4; q++)
			{
				const double apq = a[p][q];
				if (std::fabs (apq) <= 1e-12)
					continue;
				const double tau = (a[q][q] - a[p][p]) / (2.0 * apq);
				const double t = (tau >= 0.0) ? (1.0 / (tau + std::sqrt (1.0 + tau * tau)))
				                              : (-1.0 / (-tau + std::sqrt (1.0 + tau * tau)));
				const double c = 1.0 / std::sqrt (1.0 + t * t);
				const double s = t * c;

				a[p][p] -= t * apq;
				a[q][q] += t * apq;
				a[p][q] = a[q][p] = 0.0;

				for (int k = 0; k < 4; k++)
				{
					if (k != p && k != q)
					{
						const double akp = a[k][p], akq = a[k][q];
						a[k][p] = a[p][k] = c * akp - s * akq;
						a[k][q] = a[q][k] = s * akp + c * akq;
					}
					const double vkp = v[k][p], vkq = v[k][q];
					v[k][p] = c * vkp - s * vkq;
					v[k][q] = s * vkp + c * vkq;
				}
			}
		}
	}
}

RigidSE3 SolveWeightedKabsch (const std::vector<Vec3> &src, const std::vector<Vec3> &dst,
                              const std::vector<float> &weights)
{
	Vec3  p_bar {}, q_bar {};
	double w_sum = 0.0;

	for (size_t i = 0u; i < src.size (); i++)
	{
		const double w = static_cast<double> (weights[i]);
		if (w <= 1e-9)
			continue;
		p_bar.x += static_cast<float> (w * src[i].x);
		p_bar.y += static_cast<float> (w * src[i].y);
		p_bar.z += static_cast<float> (w * src[i].z);
		q_bar.x += static_cast<float> (w * dst[i].x);
		q_bar.y += static_cast<float> (w * dst[i].y);
		q_bar.z += static_cast<float> (w * dst[i].z);
		w_sum += w;
	}
	if (w_sum <= 1e-8)
		return {};

	const float inv_w = static_cast<float> (1.0 / w_sum);
	p_bar = p_bar * inv_w;
	q_bar = q_bar * inv_w;

	double s[3][3] {};
	for (size_t i = 0u; i < src.size (); i++)
	{
		const double w = static_cast<double> (weights[i]);
		if (w <= 1e-9)
			continue;
		const Vec3 dp = src[i] - p_bar;
		const Vec3 dq = dst[i] - q_bar;
		const double p_arr[3] = {dp.x, dp.y, dp.z};
		const double q_arr[3] = {dq.x, dq.y, dq.z};
		for (int a = 0; a < 3; a++)
			for (int b = 0; b < 3; b++)
				s[a][b] += w * p_arr[a] * q_arr[b];
	}

	double nmat[4][4] {};
	nmat[0][0] = s[0][0] + s[1][1] + s[2][2];
	nmat[1][1] = s[0][0] - s[1][1] - s[2][2];
	nmat[2][2] = -s[0][0] + s[1][1] - s[2][2];
	nmat[3][3] = -s[0][0] - s[1][1] + s[2][2];
	nmat[0][1] = nmat[1][0] = s[1][2] - s[2][1];
	nmat[0][2] = nmat[2][0] = s[2][0] - s[0][2];
	nmat[0][3] = nmat[3][0] = s[0][1] - s[1][0];
	nmat[1][2] = nmat[2][1] = s[0][1] + s[1][0];
	nmat[1][3] = nmat[3][1] = s[2][0] + s[0][2];
	nmat[2][3] = nmat[3][2] = s[1][2] + s[2][1];

	double eigvec[4][4] {};
	JacobiMaxEig4x4 (nmat, eigvec);
	int best_col = 0;
	for (int c = 1; c < 4; c++)
	{
		if (nmat[c][c] > nmat[best_col][best_col])
			best_col = c;
	}

	Quat q_opt {
		static_cast<float> (eigvec[1][best_col]),
		static_cast<float> (eigvec[2][best_col]),
		static_cast<float> (eigvec[3][best_col]),
		static_cast<float> (eigvec[0][best_col]),
	};
	float r9[9] {};
	QuatToRot3x3 (q_opt, r9);
	const Vec3 rp {
		r9[0] * p_bar.x + r9[1] * p_bar.y + r9[2] * p_bar.z,
		r9[3] * p_bar.x + r9[4] * p_bar.y + r9[5] * p_bar.z,
		r9[6] * p_bar.x + r9[7] * p_bar.y + r9[8] * p_bar.z,
	};
	return ComposeFromRotTrans (r9, q_bar - rp);
}

struct LoadedSurface
{
	uint32_t              first_vert = 0u;
	uint32_t              num_verts = 0u;
	std::vector<uint32_t> indices;
};

struct LoadedModel
{
	std::string                qpath;
	std::string                stem;
	int                        flags = 0;
	uint32_t                   num_vbo_verts = 0u;
	uint32_t                   num_poses = 0u;
	std::vector<std::string>   pose_names;
	std::vector<LoadedSurface> surfaces;
	std::vector<Vec3>          pose_positions; // [num_poses * num_vbo_verts] in model QU
};

std::string NormalizeLower (std::string s)
{
	for (char &ch : s)
	{
		if (ch == '\\')
			ch = '/';
		else
			ch = static_cast<char> (std::tolower (static_cast<unsigned char> (ch)));
	}
	return s;
}

std::string ExtractStem (const std::string &qpath)
{
	const size_t slash = qpath.find_last_of ('/');
	const size_t start = (slash == std::string::npos) ? 0u : (slash + 1u);
	const size_t dot = qpath.find_last_of ('.');
	const size_t end = (dot != std::string::npos && dot > start) ? dot : qpath.size ();
	return qpath.substr (start, end - start);
}

size_t SkipMdlSkins (const uint8_t *buf, size_t size, size_t off, int nskins, int skin_bytes)
{
	for (int i = 0; i < nskins; i++)
	{
		if (off + 4u > size)
			return size + 1u;
		const int stype = ReadI32 (buf + off);
		off += 4u;
		if (stype == 0)
		{
			off += static_cast<size_t> (skin_bytes);
		}
		else
		{
			if (off + 4u > size)
				return size + 1u;
			const int g = ReadI32 (buf + off);
			if (g < 0 || g > 1024)
				return size + 1u;
			off += 4u + static_cast<size_t> (g) * (4u + static_cast<size_t> (skin_bytes));
		}
		if (off > size)
			return size + 1u;
	}
	return off;
}

struct MdlFrameSlice
{
	std::string        name;
	std::vector<Vec3>  raw_verts;
};

bool ReadMdlFrames (const uint8_t *buf, size_t size, size_t off, int nframes, int nverts,
                    const float scale[3], const float scale_org[3], std::vector<MdlFrameSlice> &out_frames)
{
	for (int f = 0; f < nframes; f++)
	{
		if (off + 4u > size)
			return false;
		const int ftype = ReadI32 (buf + off);
		off += 4u;
		const int g = (ftype == 0) ? 1 : ReadI32 (buf + off);
		if (ftype != 0)
		{
			if (off + 12u > size || g <= 0 || g > 2048)
				return false;
			off += 12u + static_cast<size_t> (g) * 4u;
		}
		for (int k = 0; k < g; k++)
		{
			if (off + 24u + static_cast<size_t> (nverts) * 4u > size)
				return false;
			MdlFrameSlice slice;
			char          nbuf[17] {};
			std::memcpy (nbuf, buf + off + 8u, 16u);
			slice.name = nbuf;
			slice.raw_verts.resize (static_cast<size_t> (nverts));
			const uint8_t *tv = buf + off + 24u;
			for (int v = 0; v < nverts; v++)
			{
				slice.raw_verts[v] = {
					tv[v * 4 + 0] * scale[0] + scale_org[0],
					tv[v * 4 + 1] * scale[1] + scale_org[1],
					tv[v * 4 + 2] * scale[2] + scale_org[2],
				};
			}
			out_frames.push_back (std::move (slice));
			off += 24u + static_cast<size_t> (nverts) * 4u;
		}
	}
	return !out_frames.empty ();
}

struct MdlVboEntry
{
	uint32_t vi;
	int      s;
	int      t;
};

bool BuildMdlVboLayout (const uint8_t *st_ptr, const uint8_t *tri_ptr, int nv, int nt, int sw,
                        std::vector<MdlVboEntry> &out_vbo, std::vector<uint32_t> &out_indices)
{
	out_indices.assign (static_cast<size_t> (nt) * 3u, 0u);
	for (int t = 0; t < nt; t++)
	{
		const int fronts = ReadI32 (tri_ptr + t * 16);
		for (int j = 0; j < 3; j++)
		{
			const uint32_t vi = static_cast<uint32_t> (ReadI32 (tri_ptr + t * 16 + 4 + j * 4));
			if (vi >= static_cast<uint32_t> (nv))
				return false;
			int       s = ReadI32 (st_ptr + vi * 12u + 4u);
			const int tc = ReadI32 (st_ptr + vi * 12u + 8u);
			if (!fronts && ReadI32 (st_ptr + vi * 12u + 0u) != 0)
				s += sw / 2;

			uint32_t found = static_cast<uint32_t> (out_vbo.size ());
			for (uint32_t v = 0u; v < out_vbo.size (); v++)
			{
				if (out_vbo[v].vi == vi && out_vbo[v].s == s && out_vbo[v].t == tc)
				{
					found = v;
					break;
				}
			}
			if (found == out_vbo.size ())
				out_vbo.push_back ({vi, s, tc});
			out_indices[static_cast<size_t> (t) * 3u + static_cast<size_t> (2 - j)] = found;
		}
	}
	return out_vbo.size () >= 12u;
}

bool FramesHaveDeath (const std::vector<MdlFrameSlice> &frames)
{
	return std::any_of (frames.begin (), frames.end (), [] (const MdlFrameSlice &fr) {
		return QR_Rig_IsDeathFrameName (fr.name.c_str ()) != 0;
	});
}

void FillMdlOutputModel (const std::string &qpath, int flags, const std::vector<MdlFrameSlice> &frames,
                         const std::vector<MdlVboEntry> &vbo_desc, std::vector<uint32_t> &raw_idx, LoadedModel &out)
{
	out.qpath = qpath;
	out.stem = ExtractStem (qpath);
	out.flags = flags;
	out.num_vbo_verts = static_cast<uint32_t> (vbo_desc.size ());
	out.num_poses = static_cast<uint32_t> (frames.size ());
	out.pose_names.reserve (frames.size ());
	out.pose_positions.resize (frames.size () * vbo_desc.size ());
	for (size_t f = 0u; f < frames.size (); f++)
	{
		out.pose_names.push_back (frames[f].name);
		for (size_t v = 0u; v < vbo_desc.size (); v++)
			out.pose_positions[f * vbo_desc.size () + v] = frames[f].raw_verts[vbo_desc[v].vi];
	}
	LoadedSurface surf;
	surf.num_verts = out.num_vbo_verts;
	surf.indices = std::move (raw_idx);
	out.surfaces = {std::move (surf)};
}

struct MdlHeaderInfo
{
	int   nskins = 0, sw = 0, sh = 0, nv = 0, nt = 0, nf = 0, flags = 0;
	float scale[3] {};
	float scale_org[3] {};
};

bool ReadMdlHeaderInfo (const std::string &qpath, const uint8_t *buf, size_t size, MdlHeaderInfo &h)
{
	if (size < 84u || ReadU32 (buf) != kMdlIdent || ReadU32 (buf + 4u) != kMdlVersion)
		return false;

	for (int k = 0; k < 3; k++)
	{
		h.scale[k] = ReadF32 (buf + 8u + static_cast<size_t> (k) * 4u);
		h.scale_org[k] = ReadF32 (buf + 20u + static_cast<size_t> (k) * 4u);
	}
	h.nskins = ReadI32 (buf + 48u);
	h.sw = ReadI32 (buf + 52u);
	h.sh = ReadI32 (buf + 56u);
	h.nv = ReadI32 (buf + 60u);
	h.nt = ReadI32 (buf + 64u);
	h.nf = ReadI32 (buf + 68u);
	h.flags = ReadI32 (buf + 76u);

	if (h.nskins <= 0 || h.sw <= 0 || h.sh <= 0 || h.nv <= 0 || h.nt <= 0 || h.nf <= 0)
		return false;
	return QR_Model_CanUseRagdoll (qpath.c_str (), h.flags) &&
	       !QR_Monster_IsExcludedBoss (qpath.c_str (), nullptr, 0);
}

bool ParseMdlModel (const std::string &qpath, const uint8_t *buf, size_t size, LoadedModel &out)
{
	MdlHeaderInfo h;
	if (!ReadMdlHeaderInfo (qpath, buf, size, h))
		return false;

	size_t off = SkipMdlSkins (buf, size, 84u, h.nskins, h.sw * h.sh);
	if (off + static_cast<size_t> (h.nv) * 12u + static_cast<size_t> (h.nt) * 16u > size)
		return false;

	const uint8_t *st_ptr = buf + off;
	const uint8_t *tri_ptr = st_ptr + static_cast<size_t> (h.nv) * 12u;
	off += static_cast<size_t> (h.nv) * 12u + static_cast<size_t> (h.nt) * 16u;

	std::vector<MdlFrameSlice> frames;
	if (!ReadMdlFrames (buf, size, off, h.nf, h.nv, h.scale, h.scale_org, frames) || frames.size () < 6u)
		return false;

	std::vector<MdlVboEntry> vbo_desc;
	std::vector<uint32_t>    raw_idx;
	if (!(FramesHaveDeath (frames) || frames.size () >= 12u) ||
	    !BuildMdlVboLayout (st_ptr, tri_ptr, h.nv, h.nt, h.sw, vbo_desc, raw_idx))
		return false;

	FillMdlOutputModel (qpath, h.flags, frames, vbo_desc, raw_idx, out);
	return true;
}

bool AppendMd3Surface (const uint8_t *buf, size_t size, size_t &io_cur_ofs, int nframes, uint32_t &io_total_verts,
                       LoadedModel &out, std::vector<size_t> &ofs_xyz_list)
{
	if (io_cur_ofs + 108u > size || ReadU32 (buf + io_cur_ofs) != kMd3Ident)
		return false;
	const uint32_t nv = static_cast<uint32_t> (ReadI32 (buf + io_cur_ofs + 80u));
	const uint32_t nt = static_cast<uint32_t> (ReadI32 (buf + io_cur_ofs + 84u));
	const size_t   ofs_tri = io_cur_ofs + static_cast<size_t> (ReadI32 (buf + io_cur_ofs + 88u));
	const size_t   ofs_xyz = io_cur_ofs + static_cast<size_t> (ReadI32 (buf + io_cur_ofs + 100u));
	const size_t   next_ofs = io_cur_ofs + static_cast<size_t> (ReadI32 (buf + io_cur_ofs + 104u));
	if (next_ofs > size || ofs_tri + nt * 12u > size ||
	    ofs_xyz + static_cast<size_t> (nframes) * nv * 8u > size)
		return false;

	LoadedSurface ls;
	ls.first_vert = io_total_verts;
	ls.num_verts = nv;
	ls.indices.resize (nt * 3u);
	for (uint32_t t = 0u; t < nt; t++)
		for (uint32_t k = 0u; k < 3u; k++)
			ls.indices[t * 3u + k] = static_cast<uint32_t> (ReadI32 (buf + ofs_tri + t * 12u + (2u - k) * 4u));
	out.surfaces.push_back (std::move (ls));
	ofs_xyz_list.push_back (ofs_xyz);
	io_total_verts += nv;
	io_cur_ofs = next_ofs;
	return true;
}

bool ReadMd3FrameNames (const uint8_t *buf, size_t size, size_t ofs_frames, int nframes,
                        std::vector<std::string> &out_names)
{
	bool has_death = false;
	out_names.clear ();
	for (int f = 0; f < nframes; f++)
	{
		const size_t foff = ofs_frames + static_cast<size_t> (f) * 56u;
		if (foff + 56u > size)
			return false;
		char nb[17] {};
		std::memcpy (nb, buf + foff + 40u, 16u);
		out_names.emplace_back (nb);
		has_death = has_death || (QR_Rig_IsDeathFrameName (nb) != 0);
	}
	return has_death || nframes >= 12;
}

bool ReadMd3HeaderAndFrames (const std::string &qpath, const uint8_t *buf, size_t size, LoadedModel &out,
                             int &out_nframes, int &out_nsurfs, size_t &out_cur_ofs)
{
	if (size < 108u || ReadU32 (buf) != kMd3Ident || ReadU32 (buf + 4u) != kMd3Version)
		return false;

	const int flags = ReadI32 (buf + 72u);
	out_nframes = ReadI32 (buf + 76u);
	out_nsurfs = ReadI32 (buf + 84u);
	const int ofs_frames = ReadI32 (buf + 92u);
	const int ofs_surfs = ReadI32 (buf + 100u);
	if (out_nframes < 6 || out_nsurfs < 1 || ofs_frames < 0 || ofs_surfs < 0)
		return false;
	if (!QR_Model_CanUseRagdoll (qpath.c_str (), flags) || QR_Monster_IsExcludedBoss (qpath.c_str (), nullptr, 0))
		return false;
	if (!ReadMd3FrameNames (buf, size, static_cast<size_t> (ofs_frames), out_nframes, out.pose_names))
		return false;

	out.qpath = qpath;
	out.stem = ExtractStem (qpath);
	out.flags = flags;
	out.num_poses = static_cast<uint32_t> (out_nframes);
	out_cur_ofs = static_cast<size_t> (ofs_surfs);
	return true;
}

bool ParseMd3Model (const std::string &qpath, const uint8_t *buf, size_t size, LoadedModel &out)
{
	int    nframes = 0, nsurfs = 0;
	size_t cur_ofs = 0u;
	if (!ReadMd3HeaderAndFrames (qpath, buf, size, out, nframes, nsurfs, cur_ofs))
		return false;

	uint32_t            total_verts = 0u;
	std::vector<size_t> ofs_xyz_list;
	out.surfaces.clear ();
	for (int s = 0; s < nsurfs; s++)
	{
		if (!AppendMd3Surface (buf, size, cur_ofs, nframes, total_verts, out, ofs_xyz_list))
			return false;
	}

	out.num_vbo_verts = total_verts;
	out.pose_positions.resize (static_cast<size_t> (nframes) * total_verts);
	for (int f = 0; f < nframes; f++)
	{
		for (size_t s = 0u; s < out.surfaces.size (); s++)
		{
			const uint32_t nv = out.surfaces[s].num_verts;
			const size_t   base = ofs_xyz_list[s] + static_cast<size_t> (f) * nv * 8u;
			const uint32_t vb = out.surfaces[s].first_vert;
			for (uint32_t v = 0u; v < nv; v++)
			{
				const uint8_t *vp = buf + base + v * 8u;
				out.pose_positions[static_cast<size_t> (f) * total_verts + vb + v] = {
					ReadI16 (vp + 0u) * kMd3Scale,
					ReadI16 (vp + 2u) * kMd3Scale,
					ReadI16 (vp + 4u) * kMd3Scale,
				};
			}
		}
	}
	return total_verts >= 12u;
}

uint32_t SelectReferenceBindPose (const LoadedModel &m)
{
	const char *const kPref[] = {"stand", "idle", "wait", "hover"};
	for (const char *kw : kPref)
	{
		for (uint32_t f = 0u; f < m.num_poses; f++)
		{
			const std::string low = NormalizeLower (m.pose_names[f]);
			if (low.find (kw) != std::string::npos && !QR_Rig_IsDeathFrameName (m.pose_names[f].c_str ()))
				return f;
		}
	}
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		if (!QR_Rig_IsDeathFrameName (m.pose_names[f].c_str ()))
			return f;
	}
	return 0u;
}

struct WeldedMesh
{
	uint32_t                         num_welded = 0u;
	std::vector<uint32_t>            vbo_to_welded;
	std::vector<Vec3>                pose_pos; // [num_poses * num_welded]
	std::vector<std::vector<uint32_t>> adj;
};

void ConnectDisconnectedComponents (uint32_t n_w, const std::vector<Vec3> &ref_pos, std::vector<std::vector<uint32_t>> &adj)
{
	std::vector<int> comp (n_w, -1);
	int              num_comp = 0;

	for (uint32_t i = 0u; i < n_w; i++)
	{
		if (comp[i] >= 0)
			continue;
		std::vector<uint32_t> q {i};
		comp[i] = num_comp;
		for (size_t head = 0u; head < q.size (); head++)
		{
			for (uint32_t nb : adj[q[head]])
			{
				if (comp[nb] < 0)
				{
					comp[nb] = num_comp;
					q.push_back (nb);
				}
			}
		}
		num_comp++;
	}

	while (num_comp > 1)
	{
		float    best_d2 = 1e30f;
		uint32_t best_a = 0u, best_b = 0u;
		for (uint32_t a = 0u; a < n_w; a++)
		{
			if (comp[a] != 0)
				continue;
			for (uint32_t b = 0u; b < n_w; b++)
			{
				if (comp[b] == 0)
					continue;
				const float d2 = LenSq (ref_pos[a] - ref_pos[b]);
				if (d2 < best_d2)
				{
					best_d2 = d2;
					best_a = a;
					best_b = b;
				}
			}
		}
		adj[best_a].push_back (best_b);
		adj[best_b].push_back (best_a);
		const int merged = comp[best_b];
		for (uint32_t i = 0u; i < n_w; i++)
		{
			if (comp[i] == merged)
				comp[i] = 0;
		}
		num_comp--;
	}
}

WeldedMesh BuildWeldedMesh (const LoadedModel &m, uint32_t f_ref)
{
	WeldedMesh wm;
	const uint32_t nv = m.num_vbo_verts;
	wm.vbo_to_welded.resize (nv, 0u);
	std::vector<uint32_t> welded_rep;
	std::unordered_map<uint64_t, std::vector<uint32_t>> grid;

	for (uint32_t v = 0u; v < nv; v++)
	{
		const Vec3     p = m.pose_positions[static_cast<size_t> (f_ref) * nv + v];
		const uint64_t qx = static_cast<uint64_t> (static_cast<int64_t> (std::llround (p.x * 20.0f)));
		const uint64_t qy = static_cast<uint64_t> (static_cast<int64_t> (std::llround (p.y * 20.0f)));
		const uint64_t qz = static_cast<uint64_t> (static_cast<int64_t> (std::llround (p.z * 20.0f)));
		const uint64_t key = (qx * 73856093ull) ^ (qy * 19349663ull) ^ (qz * 83492791ull);

		uint32_t found = UINT32_MAX;
		for (uint32_t cand : grid[key])
		{
			if (LenSq (m.pose_positions[static_cast<size_t> (f_ref) * nv + welded_rep[cand]] - p) < 1e-4f)
			{
				found = cand;
				break;
			}
		}
		if (found == UINT32_MAX)
		{
			found = static_cast<uint32_t> (welded_rep.size ());
			welded_rep.push_back (v);
			grid[key].push_back (found);
		}
		wm.vbo_to_welded[v] = found;
	}

	wm.num_welded = static_cast<uint32_t> (welded_rep.size ());
	wm.pose_pos.resize (static_cast<size_t> (m.num_poses) * wm.num_welded);
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		for (uint32_t u = 0u; u < wm.num_welded; u++)
			wm.pose_pos[static_cast<size_t> (f) * wm.num_welded + u] =
				m.pose_positions[static_cast<size_t> (f) * nv + welded_rep[u]];
	}

	wm.adj.resize (wm.num_welded);
	for (const auto &s : m.surfaces)
	{
		for (size_t i = 0u; i + 2u < s.indices.size (); i += 3u)
		{
			const uint32_t w[3] = {
				wm.vbo_to_welded[s.first_vert + s.indices[i + 0u]],
				wm.vbo_to_welded[s.first_vert + s.indices[i + 1u]],
				wm.vbo_to_welded[s.first_vert + s.indices[i + 2u]],
			};
			for (int e = 0; e < 3; e++)
			{
				const uint32_t a = w[e], b = w[(e + 1) % 3];
				if (a != b)
				{
					wm.adj[a].push_back (b);
					wm.adj[b].push_back (a);
				}
			}
		}
	}
	for (auto &lst : wm.adj)
	{
		std::sort (lst.begin (), lst.end ());
		lst.erase (std::unique (lst.begin (), lst.end ()), lst.end ());
	}
	std::vector<Vec3> ref_pos (wm.pose_pos.begin () + static_cast<size_t> (f_ref) * wm.num_welded,
	                           wm.pose_pos.begin () + static_cast<size_t> (f_ref + 1u) * wm.num_welded);
	ConnectDisconnectedComponents (wm.num_welded, ref_pos, wm.adj);
	return wm;
}

std::vector<uint32_t> SelectSamplePoses (const LoadedModel &m, uint32_t f_ref)
{
	std::vector<uint32_t> poses;
	if (m.num_poses <= 48u)
	{
		poses.resize (m.num_poses);
		std::iota (poses.begin (), poses.end (), 0u);
		return poses;
	}

	std::vector<uint8_t> picked (m.num_poses, 0u);
	picked[f_ref] = 1u;
	poses.push_back (f_ref);
	const uint32_t stride = std::max (1u, m.num_poses / 40u);
	for (uint32_t f = 0u; f < m.num_poses && poses.size () < 48u; f += stride)
	{
		if (!picked[f])
		{
			picked[f] = 1u;
			poses.push_back (f);
		}
	}
	for (uint32_t f = 0u; f < m.num_poses && poses.size () < 48u; f++)
	{
		if (!picked[f] && QR_Rig_IsDeathFrameName (m.pose_names[f].c_str ()))
		{
			picked[f] = 1u;
			poses.push_back (f);
		}
	}
	return poses;
}

struct SsdrSolution
{
	uint32_t                            num_bones = 0u;
	std::vector<int>                    parents;
	std::vector<std::array<uint8_t, 4>> w_idx;
	std::vector<std::array<float, 4>>   w_val;
	std::vector<RigidSE3>               bone_xforms; // [num_poses * num_bones], rigid model delta from f_ref
	std::vector<Vec3>                   bind_pos;
	std::vector<std::string>            bone_names;
};

void InitBoneClustersKMeansPP (const WeldedMesh &wm, uint32_t f_ref, const std::vector<uint32_t> &sample_poses,
                               int num_bones, std::vector<int> &out_cluster)
{
	const uint32_t nu = wm.num_welded;
	const uint32_t ns = static_cast<uint32_t> (sample_poses.size ());

	auto vert_dist2 = [&] (uint32_t a, uint32_t b) {
		float d = LenSq (wm.pose_pos[static_cast<size_t> (f_ref) * nu + a] -
		                 wm.pose_pos[static_cast<size_t> (f_ref) * nu + b]) *
		          0.25f;
		for (uint32_t si = 0u; si < ns; si += std::max (1u, ns / 12u))
		{
			const uint32_t f = sample_poses[si];
			const Vec3 da = wm.pose_pos[static_cast<size_t> (f) * nu + a] -
			                wm.pose_pos[static_cast<size_t> (f_ref) * nu + a];
			const Vec3 db = wm.pose_pos[static_cast<size_t> (f) * nu + b] -
			                wm.pose_pos[static_cast<size_t> (f_ref) * nu + b];
			d += LenSq (da - db);
		}
		return d;
	};

	std::vector<uint32_t> seeds {0u};
	std::vector<float>    min_d2 (nu, 1e30f);
	for (int b = 1; b < num_bones; b++)
	{
		const uint32_t last = seeds.back ();
		uint32_t       next = 0u;
		float          max_d = -1.0f;
		for (uint32_t u = 0u; u < nu; u++)
		{
			const float d = vert_dist2 (u, last);
			if (d < min_d2[u])
				min_d2[u] = d;
			if (min_d2[u] > max_d)
			{
				max_d = min_d2[u];
				next = u;
			}
		}
		seeds.push_back (next);
	}

	out_cluster.resize (nu, 0);
	for (uint32_t u = 0u; u < nu; u++)
	{
		int   best_b = 0;
		float best_d = 1e30f;
		for (int b = 0; b < num_bones; b++)
		{
			const float d = vert_dist2 (u, seeds[b]);
			if (d < best_d)
			{
				best_d = d;
				best_b = b;
			}
		}
		out_cluster[u] = best_b;
	}
}

void ProjectSimplex4 (double w[4])
{
	double sorted[4] = {w[0], w[1], w[2], w[3]};
	std::sort (sorted, sorted + 4, std::greater<double> ());
	double cum = 0.0, theta = 0.0;
	for (int k = 0; k < 4; k++)
	{
		cum += sorted[k];
		const double t = (cum - 1.0) / static_cast<double> (k + 1);
		if (k == 3 || (t >= sorted[k + 1] && sorted[k] > t))
		{
			theta = t;
			break;
		}
	}
	for (int i = 0; i < 4; i++)
		w[i] = std::max (0.0, w[i] - theta);
}

void BuildNormalEquations4 (const std::vector<Vec3> &preds, const std::vector<Vec3> &obs, double a[4][4], double b[4])
{
	const size_t ns = obs.size ();
	for (size_t s = 0u; s < ns; s++)
	{
		const Vec3 rhs_v = obs[s];
		for (int i = 0; i < 4; i++)
		{
			const Vec3 &pi = preds[static_cast<size_t> (i) * ns + s];
			b[i] += static_cast<double> (Dot (pi, rhs_v));
			for (int j = i; j < 4; j++)
				a[i][j] += static_cast<double> (Dot (pi, preds[static_cast<size_t> (j) * ns + s]));
		}
	}
	for (int i = 0; i < 4; i++)
	{
		a[i][i] += 1e-3;
		for (int j = 0; j < i; j++)
			a[i][j] = a[j][i];
	}
}

void ComputeSimplexNNLS4 (const Vec3 target[1], const std::vector<Vec3> &preds, const std::vector<Vec3> &obs,
                         float w_out[4])
{
	(void)target;
	double a[4][4] {}, b[4] {};
	BuildNormalEquations4 (preds, obs, a, b);

	double w[4] = {0.25, 0.25, 0.25, 0.25};
	double l = 0.0;
	for (int i = 0; i < 4; i++)
		for (int j = 0; j < 4; j++)
			l += std::fabs (a[i][j]);
	const double step = (l > 1e-6) ? (1.0 / l) : 1.0;

	for (int it = 0; it < 20; it++)
	{
		double g[4] {};
		for (int i = 0; i < 4; i++)
		{
			g[i] = -b[i];
			for (int j = 0; j < 4; j++)
				g[i] += a[i][j] * w[j];
			w[i] -= step * g[i];
		}
		ProjectSimplex4 (w);
	}

	float sum = 0.0f;
	for (int i = 0; i < 4; i++)
	{
		w_out[i] = static_cast<float> (w[i]);
		sum += w_out[i];
	}
	if (sum > 1e-6f)
	{
		for (int i = 0; i < 4; i++)
			w_out[i] /= sum;
	}
	else
	{
		w_out[0] = 1.0f;
		w_out[1] = w_out[2] = w_out[3] = 0.0f;
	}
}

void UpdateBoneTransformsForPose (const WeldedMesh &wm, uint32_t f_ref, uint32_t f, int num_bones,
                                  const std::vector<std::array<uint8_t, 4>> &w_idx,
                                  const std::vector<std::array<float, 4>>   &w_val,
                                  std::vector<RigidSE3> &io_pose_bones)
{
	if (f == f_ref)
	{
		for (int b = 0; b < num_bones; b++)
			io_pose_bones[b] = RigidSE3 {};
		return;
	}

	const uint32_t nu = wm.num_welded;
	for (int b = 0; b < num_bones; b++)
	{
		std::vector<Vec3>  src, dst;
		std::vector<float> kweights;
		src.reserve (nu / 2u);
		dst.reserve (nu / 2u);
		kweights.reserve (nu / 2u);

		for (uint32_t u = 0u; u < nu; u++)
		{
			float wb = 0.0f;
			for (int k = 0; k < 4; k++)
			{
				if (w_idx[u][k] == static_cast<uint8_t> (b))
					wb += w_val[u][k];
			}
			if (wb <= 0.02f)
				continue;

			const Vec3 p0 = wm.pose_pos[static_cast<size_t> (f_ref) * nu + u];
			const Vec3 pf = wm.pose_pos[static_cast<size_t> (f) * nu + u];
			Vec3       other_sum {};
			for (int k = 0; k < 4; k++)
			{
				const uint8_t bk = w_idx[u][k];
				const float   wk = w_val[u][k];
				if (wk > 0.0f && bk != static_cast<uint8_t> (b))
					other_sum = other_sum + TransformPoint (io_pose_bones[bk], p0) * wk;
			}
			src.push_back (p0);
			dst.push_back ((pf - other_sum) * (1.0f / wb));
			kweights.push_back (wb * wb);
		}

		if (src.size () >= 3u)
			io_pose_bones[b] = SolveWeightedKabsch (src, dst, kweights);
	}
}

void UpdateVertexWeightsFromBones (const WeldedMesh &wm, uint32_t f_ref, const std::vector<uint32_t> &sample_poses,
                                   int num_bones, const std::vector<RigidSE3> &sample_xforms,
                                   std::vector<std::array<uint8_t, 4>> &w_idx,
                                   std::vector<std::array<float, 4>>   &w_val)
{
	const uint32_t nu = wm.num_welded;
	const uint32_t ns = static_cast<uint32_t> (sample_poses.size ());

	std::vector<Vec3> centroids (num_bones);
	std::vector<float> csum (num_bones, 0.0f);
	for (uint32_t u = 0u; u < nu; u++)
	{
		const Vec3 p0 = wm.pose_pos[static_cast<size_t> (f_ref) * nu + u];
		for (int k = 0; k < 4; k++)
		{
			const uint8_t b = w_idx[u][k];
			const float   w = w_val[u][k];
			centroids[b] = centroids[b] + p0 * w;
			csum[b] += w;
		}
	}
	for (int b = 0; b < num_bones; b++)
	{
		if (csum[b] > 1e-4f)
			centroids[b] = centroids[b] * (1.0f / csum[b]);
	}

	std::vector<Vec3> obs (ns);
	std::vector<Vec3> preds (4u * ns);
	for (uint32_t u = 0u; u < nu; u++)
	{
		const Vec3 p0 = wm.pose_pos[static_cast<size_t> (f_ref) * nu + u];
		std::vector<std::pair<float, int>> ranked (num_bones);
		for (int b = 0; b < num_bones; b++)
		{
			float err = LenSq (p0 - centroids[b]) * 0.015f;
			for (uint32_t si = 0u; si < ns; si++)
			{
				const Vec3 pred = TransformPoint (sample_xforms[si * static_cast<size_t> (num_bones) + b], p0);
				const Vec3 diff = pred - wm.pose_pos[static_cast<size_t> (sample_poses[si]) * nu + u];
				err += LenSq (diff);
			}
			ranked[b] = {err, b};
		}
		std::partial_sort (ranked.begin (), ranked.begin () + 4, ranked.end ());

		for (uint32_t si = 0u; si < ns; si++)
		{
			obs[si] = wm.pose_pos[static_cast<size_t> (sample_poses[si]) * nu + u];
			for (int k = 0; k < 4; k++)
				preds[static_cast<size_t> (k) * ns + si] =
					TransformPoint (sample_xforms[si * static_cast<size_t> (num_bones) + ranked[k].second], p0);
		}
		Vec3  dummy[1];
		float w4[4] {};
		ComputeSimplexNNLS4 (dummy, preds, obs, w4);
		for (int k = 0; k < 4; k++)
		{
			w_idx[u][k] = static_cast<uint8_t> (ranked[k].second);
			w_val[u][k] = w4[k];
		}
	}
}

void SmoothVertexWeights (const WeldedMesh &wm, int num_bones, std::vector<std::array<uint8_t, 4>> &w_idx,
                          std::vector<std::array<float, 4>> &w_val)
{
	const uint32_t nu = wm.num_welded;
	auto           dense = std::vector<float> (nu * static_cast<size_t> (num_bones), 0.0f);
	for (uint32_t u = 0u; u < nu; u++)
	{
		for (int k = 0; k < 4; k++)
			dense[u * num_bones + w_idx[u][k]] += w_val[u][k];
	}

	std::vector<float> next_dense = dense;
	for (uint32_t u = 0u; u < nu; u++)
	{
		if (wm.adj[u].empty ())
			continue;
		const float inv_deg = 1.0f / static_cast<float> (wm.adj[u].size ());
		for (int b = 0; b < num_bones; b++)
		{
			float avg = 0.0f;
			for (uint32_t nb : wm.adj[u])
				avg += dense[nb * num_bones + b];
			avg *= inv_deg;
			next_dense[u * num_bones + b] = 0.88f * dense[u * num_bones + b] + 0.12f * avg;
		}
	}

	for (uint32_t u = 0u; u < nu; u++)
	{
		std::vector<std::pair<float, int>> top (num_bones);
		for (int b = 0; b < num_bones; b++)
			top[b] = {-next_dense[u * num_bones + b], b};
		std::partial_sort (top.begin (), top.begin () + 4, top.end ());
		float sum = 0.0f;
		for (int k = 0; k < 4; k++)
		{
			w_idx[u][k] = static_cast<uint8_t> (top[k].second);
			w_val[u][k] = std::max (0.0f, -top[k].first);
			sum += w_val[u][k];
		}
		if (sum > 1e-6f)
		{
			for (int k = 0; k < 4; k++)
				w_val[u][k] /= sum;
		}
	}
}

void ComputeBoneCentroidsAndBounds (const WeldedMesh &wm, uint32_t f_ref, int nb,
                                     const std::vector<std::array<uint8_t, 4>> &w_idx,
                                     const std::vector<std::array<float, 4>> &w_val,
                                     std::vector<Vec3> &out_cent, Vec3 out_bounds[2])
{
	const uint32_t nu = wm.num_welded;
	out_cent.assign (nb, Vec3 {});
	std::vector<float> mass (nb, 0.0f);
	out_bounds[0] = {1e30f, 1e30f, 1e30f};
	out_bounds[1] = {-1e30f, -1e30f, -1e30f};

	for (uint32_t u = 0u; u < nu; u++)
	{
		const Vec3 p = wm.pose_pos[static_cast<size_t> (f_ref) * nu + u];
		out_bounds[0] = {std::min (out_bounds[0].x, p.x), std::min (out_bounds[0].y, p.y),
		                 std::min (out_bounds[0].z, p.z)};
		out_bounds[1] = {std::max (out_bounds[1].x, p.x), std::max (out_bounds[1].y, p.y),
		                 std::max (out_bounds[1].z, p.z)};
		for (int k = 0; k < 4; k++)
		{
			const int   b = w_idx[u][k];
			const float w = w_val[u][k];
			out_cent[b] = out_cent[b] + p * w;
			mass[b] += w;
		}
	}
	for (int b = 0; b < nb; b++)
		out_cent[b] = (mass[b] > 1e-4f) ? (out_cent[b] * (1.0f / mass[b])) : Vec3 {};
}

void BuildBoneMSTOrder (const WeldedMesh &wm, const std::vector<std::array<uint8_t, 4>> &w_idx,
                        const std::vector<Vec3> &cent, const Vec3 &bmin, const Vec3 &bmax,
                        std::vector<int> &out_order, std::vector<int> &out_old_parent)
{
	const int      nb = static_cast<int> (cent.size ());
	const uint32_t nu = wm.num_welded;
	const Vec3     torso {0.5f * (bmin.x + bmax.x), 0.5f * (bmin.y + bmax.y), bmin.z + 0.45f * (bmax.z - bmin.z)};
	int            root_old = 0;

	for (int b = 1; b < nb; b++)
	{
		if (LenSq (cent[b] - torso) < LenSq (cent[root_old] - torso))
			root_old = b;
	}

	std::vector<float> edge_w (static_cast<size_t> (nb) * nb, 0.0f);
	for (uint32_t u = 0u; u < nu; u++)
	{
		for (uint32_t nb_u : wm.adj[u])
		{
			if (w_idx[u][0] != w_idx[nb_u][0])
				edge_w[w_idx[u][0] * nb + w_idx[nb_u][0]] += 1.0f;
		}
	}

	std::vector<bool> in_tree (nb, false);
	out_old_parent.assign (nb, -1);
	out_order = {root_old};
	in_tree[root_old] = true;
	while (static_cast<int> (out_order.size ()) < nb)
	{
		int   best_par = root_old, best_child = -1;
		float best_score = -1e30f;
		for (int c = 0; c < nb; c++)
		{
			if (in_tree[c])
				continue;
			for (int p : out_order)
			{
				const float dist = std::sqrt (LenSq (cent[c] - cent[p]));
				const float score = (edge_w[c * nb + p] + edge_w[p * nb + c] + 0.25f) / (dist + 2.0f);
				if (score > best_score)
				{
					best_score = score;
					best_par = p;
					best_child = c;
				}
			}
		}
		if (best_child < 0)
			break;
		in_tree[best_child] = true;
		out_old_parent[best_child] = best_par;
		out_order.push_back (best_child);
	}
}

int FindHeadBoneIdx (const std::vector<Vec3> &new_cent, const Vec3 &bmin, const Vec3 &span, const Vec3 &mid)
{
	int   head_b = -1;
	float best_head = -1e30f;
	for (size_t b = 1u; b < new_cent.size (); b++)
	{
		const float top_norm = (new_cent[b].z - bmin.z) / span.z;
		const float lat = std::fabs (new_cent[b].y - mid.y) / span.y;
		if (top_norm > 0.68f && lat < 0.22f && top_norm > best_head)
		{
			best_head = top_norm;
			head_b = static_cast<int> (b);
		}
	}
	return head_b;
}

void AssignAnatomicalNames (const std::vector<Vec3> &new_cent, const Vec3 &bmin, const Vec3 &bmax,
                          std::vector<std::string> &out_names)
{
	const int  nb = static_cast<int> (new_cent.size ());
	const Vec3 span {std::max (1.0f, bmax.x - bmin.x), std::max (1.0f, bmax.y - bmin.y), std::max (1.0f, bmax.z - bmin.z)};
	const Vec3 mid = (bmin + bmax) * 0.5f;
	out_names.assign (nb, "pelvis");

	const int head_b = FindHeadBoneIdx (new_cent, bmin, span, mid);
	int arm_l = 0, arm_r = 0, leg_l = 0, leg_r = 0, spine_n = 0, tail_n = 0;
	for (int b = 1; b < nb; b++)
	{
		if (b == head_b)
		{
			out_names[b] = "head";
			continue;
		}
		const float z_norm = (new_cent[b].z - bmin.z) / span.z;
		const float y_off = (new_cent[b].y - mid.y) / span.y;
		if (std::fabs (y_off) < 0.16f)
			out_names[b] = (z_norm < 0.35f) ? ("tail_" + std::to_string (++tail_n)) : ("spine_" + std::to_string (++spine_n));
		else if (z_norm >= 0.45f)
			out_names[b] = (y_off > 0.0f) ? ((arm_l++ == 0) ? "upper_arm_l" : "lower_arm_l_" + std::to_string (arm_l))
			                              : ((arm_r++ == 0) ? "upper_arm_r" : "lower_arm_r_" + std::to_string (arm_r));
		else
			out_names[b] = (y_off > 0.0f) ? ((leg_l++ == 0) ? "thigh_l" : "shin_l_" + std::to_string (leg_l))
			                              : ((leg_r++ == 0) ? "thigh_r" : "shin_r_" + std::to_string (leg_r));
	}
}

void BuildTreeAndNames (const LoadedModel &m, const WeldedMesh &wm, uint32_t f_ref, SsdrSolution &sol)
{
	const int          nb = static_cast<int> (sol.num_bones);
	const uint32_t     nu = wm.num_welded;
	std::vector<Vec3>  cent;
	Vec3               bounds[2];
	std::vector<int>   order, old_parent;

	ComputeBoneCentroidsAndBounds (wm, f_ref, nb, sol.w_idx, sol.w_val, cent, bounds);
	const Vec3 &bmin = bounds[0], &bmax = bounds[1];
	BuildBoneMSTOrder (wm, sol.w_idx, cent, bmin, bmax, order, old_parent);

	std::vector<int> old_to_new (nb, 0);
	for (int ni = 0; ni < nb; ni++)
		old_to_new[order[ni]] = ni;

	SsdrSolution sorted;
	sorted.num_bones = sol.num_bones;
	sorted.parents.resize (nb, -1);
	sorted.w_idx = sol.w_idx;
	sorted.w_val = sol.w_val;
	for (uint32_t u = 0u; u < nu; u++)
		for (int k = 0; k < 4; k++)
			sorted.w_idx[u][k] = static_cast<uint8_t> (old_to_new[sol.w_idx[u][k]]);
	sorted.bone_xforms.resize (static_cast<size_t> (m.num_poses) * nb);
	for (uint32_t f = 0u; f < m.num_poses; f++)
		for (int ni = 0; ni < nb; ni++)
			sorted.bone_xforms[static_cast<size_t> (f) * nb + ni] = sol.bone_xforms[static_cast<size_t> (f) * nb + order[ni]];
	for (int ni = 1; ni < nb; ni++)
		sorted.parents[ni] = old_to_new[old_parent[order[ni]]];

	std::vector<Vec3> new_cent (nb);
	for (int ni = 0; ni < nb; ni++)
		new_cent[ni] = cent[order[ni]];

	sorted.bind_pos.resize (nb);
	sorted.bind_pos[0] = new_cent[0];
	for (int b = 1; b < nb; b++)
	{
		Vec3  bnd {};
		float bw = 0.0f;
		for (uint32_t u = 0u; u < nu; u++)
		{
			if (sorted.w_idx[u][0] != b)
				continue;
			for (uint32_t v_nb : wm.adj[u])
			{
				if (sorted.w_idx[v_nb][0] == sorted.parents[b])
				{
					bnd = bnd + (wm.pose_pos[static_cast<size_t> (f_ref) * nu + u] +
					             wm.pose_pos[static_cast<size_t> (f_ref) * nu + v_nb]) *
					                0.5f;
					bw += 1.0f;
				}
			}
		}
		sorted.bind_pos[b] = (bw > 0.0f) ? (bnd * (1.0f / bw)) : (new_cent[sorted.parents[b]] * 0.72f + new_cent[b] * 0.28f);
	}
	AssignAnatomicalNames (new_cent, bmin, bmax, sorted.bone_names);
	sol = std::move (sorted);
}

SsdrSolution SolveSSDR (const LoadedModel &m, const WeldedMesh &wm, uint32_t f_ref)
{
	const int                   nb = std::clamp (static_cast<int> (wm.num_welded / 18u), 6, 12);
	const std::vector<uint32_t> samples = SelectSamplePoses (m, f_ref);
	const uint32_t              nu = wm.num_welded;
	const uint32_t              ns = static_cast<uint32_t> (samples.size ());

	std::vector<int> clusters;
	InitBoneClustersKMeansPP (wm, f_ref, samples, nb, clusters);

	std::vector<std::array<uint8_t, 4>> w_idx (nu);
	std::vector<std::array<float, 4>>   w_val (nu);
	for (uint32_t u = 0u; u < nu; u++)
	{
		w_idx[u] = {static_cast<uint8_t> (clusters[u]), 0u, 0u, 0u};
		w_val[u] = {1.0f, 0.0f, 0.0f, 0.0f};
	}

	std::vector<RigidSE3> sample_xforms (ns * static_cast<size_t> (nb));
	for (int iter = 0; iter < 8; iter++)
	{
		for (uint32_t si = 0u; si < ns; si++)
		{
			std::vector<RigidSE3> frame_b (sample_xforms.begin () + si * static_cast<size_t> (nb),
			                               sample_xforms.begin () + (si + 1u) * static_cast<size_t> (nb));
			UpdateBoneTransformsForPose (wm, f_ref, samples[si], nb, w_idx, w_val, frame_b);
			std::copy (frame_b.begin (), frame_b.end (), sample_xforms.begin () + si * static_cast<size_t> (nb));
		}
		UpdateVertexWeightsFromBones (wm, f_ref, samples, nb, sample_xforms, w_idx, w_val);
		SmoothVertexWeights (wm, nb, w_idx, w_val);
	}

	SsdrSolution sol;
	sol.num_bones = static_cast<uint32_t> (nb);
	sol.w_idx = std::move (w_idx);
	sol.w_val = std::move (w_val);
	sol.bone_xforms.resize (static_cast<size_t> (m.num_poses) * nb);
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		std::vector<RigidSE3> frame_b (nb);
		for (int pass = 0; pass < 2; pass++)
			UpdateBoneTransformsForPose (wm, f_ref, f, nb, sol.w_idx, sol.w_val, frame_b);
		std::copy (frame_b.begin (), frame_b.end (), sol.bone_xforms.begin () + static_cast<size_t> (f) * nb);
	}
	BuildTreeAndNames (m, wm, f_ref, sol);
	return sol;
}

bool BuildAndWriteQrig (const LoadedModel &m, const fs::path &out_dir)
{
	const uint32_t     f_ref = SelectReferenceBindPose (m);
	const WeldedMesh   wm = BuildWeldedMesh (m, f_ref);
	const SsdrSolution sol = SolveSSDR (m, wm, f_ref);
	const uint32_t     nb = sol.num_bones;
	const uint32_t     nv = m.num_vbo_verts;

	std::vector<float>             bind_mats (nb * 12u, 0.0f);
	std::vector<qr_md5_joint_in_t> joints (nb);
	const float                    q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	for (uint32_t b = 0u; b < nb; b++)
	{
		const float bp[3] = {sol.bind_pos[b].x, sol.bind_pos[b].y, sol.bind_pos[b].z};
		QR_Rig_Mat34FromPosQuat (bp, q_id, bind_mats.data () + b * 12u);
		joints[b] = {sol.bone_names[b].c_str (), sol.parents[b], bind_mats.data () + b * 12u};
	}

	std::vector<float> pose_mats (static_cast<size_t> (m.num_poses) * nb * 12u, 0.0f);
	for (uint32_t f = 0u; f < m.num_poses; f++)
	{
		for (uint32_t b = 0u; b < nb; b++)
		{
			const RigidSE3 &xf = sol.bone_xforms[static_cast<size_t> (f) * nb + b];
			QR_Rig_Mat34Mul (xf.mat, bind_mats.data () + b * 12u,
			                 pose_mats.data () + (static_cast<size_t> (f) * nb + b) * 12u);
		}
	}

	std::vector<qr_md5_vert_in_t>   vin (nv);
	std::vector<qr_md5_weight_in_t> win (static_cast<size_t> (nv) * 4u);
	for (uint32_t v = 0u; v < nv; v++)
	{
		const Vec3     p = m.pose_positions[static_cast<size_t> (f_ref) * nv + v];
		const uint32_t u = wm.vbo_to_welded[v];
		vin[v] = {v * 4u, 4u, {p.x, p.y, p.z}};
		for (int k = 0; k < 4; k++)
			win[v * 4u + k] = {sol.w_idx[u][k], sol.w_val[u][k]};
	}

	std::vector<qr_md5_surf_in_t> surfs (m.surfaces.size ());
	for (size_t s = 0u; s < m.surfaces.size (); s++)
	{
		surfs[s] = {m.surfaces[s].first_vert,
		            m.surfaces[s].num_verts,
		            static_cast<uint32_t> (m.surfaces[s].indices.size ()),
		            m.surfaces[s].indices.data (),
		            vin.data () + m.surfaces[s].first_vert,
		            static_cast<uint32_t> (win.size ()),
		            win.data ()};
	}

	std::vector<const char *> pnames (m.num_poses);
	for (uint32_t f = 0u; f < m.num_poses; f++)
		pnames[f] = m.pose_names[f].c_str ();

	qr_md5_build_desc_t desc = {nb, joints.data (), static_cast<uint32_t> (surfs.size ()),
	                            surfs.data (), nv, m.num_poses, pose_mats.data (), pnames.data ()};
	qr_rig_t *rig = QR_Rig_BuildFromMD5 (&desc);
	if (!rig)
		return false;

	uint8_t *blob = nullptr;
	size_t   blob_sz = 0u;
	if (!QR_Rig_Serialize (rig, &blob, &blob_sz))
	{
		QR_Rig_Free (rig);
		return false;
	}

	char fname[256];
	std::snprintf (fname, sizeof (fname), "%s_%016llx.qrig", m.stem.c_str (),
	               static_cast<unsigned long long> (rig->mesh_topology_hash));
	const fs::path out_path = out_dir / fname;
	std::ofstream  os (out_path, std::ios::binary);
	os.write (reinterpret_cast<const char *> (blob), static_cast<std::streamsize> (blob_sz));
	const bool ok = os.good ();

	if (ok)
	{
		std::cout << "Baked " << m.qpath << " -> " << out_path.filename ().string ()
		          << " (" << rig->num_parts << " parts, " << rig->num_poses << " poses, "
		          << rig->num_vbo_verts << " verts, " << blob_sz << " B)\n";
	}
	QR_Rig_FreeBuffer (blob);
	QR_Rig_Free (rig);
	return ok;
}

bool ProcessModelBytes (const std::string &qpath, const std::vector<uint8_t> &bytes, const fs::path &out_dir)
{
	const std::string low = NormalizeLower (qpath);
	LoadedModel       m;
	bool              parsed = false;
	if (low.ends_with (".mdl"))
		parsed = ParseMdlModel (low, bytes.data (), bytes.size (), m);
	else if (low.ends_with (".md3"))
		parsed = ParseMd3Model (low, bytes.data (), bytes.size (), m);

	if (!parsed)
		return false;
	return BuildAndWriteQrig (m, out_dir);
}

int ProcessPakFile (const fs::path &pak_path, const fs::path &out_dir)
{
	std::ifstream f (pak_path, std::ios::binary);
	if (!f.good ())
	{
		std::cerr << "Warning: cannot open PAK " << pak_path << "\n";
		return 0;
	}

	uint8_t hdr[12] {};
	f.read (reinterpret_cast<char *> (hdr), 12);
	if (std::memcmp (hdr, "PACK", 4) != 0)
		return 0;

	const uint32_t dir_ofs = ReadU32 (hdr + 4u);
	const uint32_t dir_len = ReadU32 (hdr + 8u);
	const uint32_t count = dir_len / 64u;
	f.seekg (dir_ofs);
	std::vector<uint8_t> dir (dir_len);
	f.read (reinterpret_cast<char *> (dir.data ()), dir_len);

	int baked = 0;
	for (uint32_t i = 0u; i < count; i++)
	{
		const uint8_t *rec = dir.data () + static_cast<size_t> (i) * 64u;
		char           name[57] {};
		std::memcpy (name, rec, 56u);
		const std::string low = NormalizeLower (name);
		if (!low.starts_with ("progs/") || (!low.ends_with (".mdl") && !low.ends_with (".md3")))
			continue;

		const uint32_t pos = ReadU32 (rec + 56u);
		const uint32_t sz = ReadU32 (rec + 60u);
		if (sz < 84u || sz > 32u * 1024u * 1024u)
			continue;
		std::vector<uint8_t> bytes (sz);
		f.seekg (pos);
		f.read (reinterpret_cast<char *> (bytes.data ()), sz);
		if (f.good () && ProcessModelBytes (low, bytes, out_dir))
			baked++;
	}
	return baked;
}

} // namespace

int main (int argc, char **argv)
{
	fs::path                 out_dir = "gfx/rigs";
	std::vector<fs::path>    paks;
	std::vector<fs::path>    models;

	for (int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		if (arg == "--out-dir" && i + 1 < argc)
			out_dir = argv[++i];
		else if (arg == "--pak" && i + 1 < argc)
			paks.emplace_back (argv[++i]);
		else if (arg == "--model" && i + 1 < argc)
			models.emplace_back (argv[++i]);
	}

	fs::create_directories (out_dir);
	QR_MonsterRules_InitDefaults ();

	int baked = 0;
	for (const fs::path &p : paks)
		baked += ProcessPakFile (p, out_dir);

	for (const fs::path &mp : models)
	{
		std::ifstream f (mp, std::ios::binary | std::ios::ate);
		if (!f.good ())
			continue;
		const std::streamsize sz = f.tellg ();
		f.seekg (0);
		std::vector<uint8_t> bytes (static_cast<size_t> (sz));
		f.read (reinterpret_cast<char *> (bytes.data ()), sz);
		if (ProcessModelBytes ("progs/" + mp.filename ().string (), bytes, out_dir))
			baked++;
	}

	QR_MonsterRules_Shutdown ();
	std::cout << "qrig_baker finished: " << baked << " monster rig(s) written to " << out_dir << "\n";
	return 0;
}
