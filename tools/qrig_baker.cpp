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
#include <qray/rig.h>
#include <qray/rig_baker.h>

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
#include <initializer_list>
#include <iostream>
#include <sstream>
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
	Vec3 operator* (float s) const { return {x * s, y * s, z * s}; }
};

struct Quat
{
	float x = 0.0f;
	float y = 0.0f;
	float z = 0.0f;
	float w = 1.0f;
};

Quat CompleteMd5Quat (float qx, float qy, float qz)
{
	const float t = 1.0f - qx * qx - qy * qy - qz * qz;
	return {qx, qy, qz, (t > 0.0f) ? -std::sqrt (t) : 0.0f};
}

Vec3 QuatRotate (const Quat &q, const Vec3 &v)
{
	const float tx = 2.0f * (q.y * v.z - q.z * v.y);
	const float ty = 2.0f * (q.z * v.x - q.x * v.z);
	const float tz = 2.0f * (q.x * v.y - q.y * v.x);
	return {
		v.x + q.w * tx + (q.y * tz - q.z * ty),
		v.y + q.w * ty + (q.z * tx - q.x * tz),
		v.z + q.w * tz + (q.x * ty - q.y * tx),
	};
}

Quat QuatMul (const Quat &a, const Quat &b)
{
	Quat r {
		a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
		a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
		a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
		a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
	};
	const float l = std::sqrt (r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
	if (l > 1e-6f)
	{
		r.x /= l;
		r.y /= l;
		r.z /= l;
		r.w /= l;
	}
	return r;
}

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

bool StrContainsCI (const std::string &hay, const char *needle)
{
	return NormalizeLower (hay).find (NormalizeLower (needle)) != std::string::npos;
}

bool ContainsAnyCI (const std::string &hay, const std::initializer_list<const char *> &kws)
{
	const std::string low = NormalizeLower (hay);
	for (const char *kw : kws)
	{
		if (low.find (kw) != std::string::npos)
			return true;
	}
	return false;
}

std::string ExtractStem (const std::string &qpath)
{
	const size_t slash = qpath.find_last_of ('/');
	const size_t start = (slash == std::string::npos) ? 0u : (slash + 1u);
	const size_t dot = qpath.find_last_of ('.');
	const size_t end = (dot != std::string::npos && dot > start) ? dot : qpath.size ();
	return qpath.substr (start, end - start);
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
	std::vector<float>         pose_positions_xyz;
};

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
	std::string       name;
	std::vector<Vec3> raw_verts;
};

bool ReadMdlFrames (const uint8_t *buf, size_t size, size_t off, int nframes, int nverts, const float scale[3],
                    const float scale_org[3], std::vector<MdlFrameSlice> &out_frames)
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
	return std::any_of (frames.begin (), frames.end (),
	                    [] (const MdlFrameSlice &fr) { return QR_Rig_IsDeathFrameName (fr.name.c_str ()) != 0; });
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
	out.pose_positions_xyz.resize (frames.size () * vbo_desc.size () * 3u);
	for (size_t f = 0u; f < frames.size (); f++)
	{
		out.pose_names.push_back (frames[f].name);
		for (size_t v = 0u; v < vbo_desc.size (); v++)
		{
			const Vec3 &p = frames[f].raw_verts[vbo_desc[v].vi];
			const size_t o = (f * vbo_desc.size () + v) * 3u;
			out.pose_positions_xyz[o + 0u] = p.x;
			out.pose_positions_xyz[o + 1u] = p.y;
			out.pose_positions_xyz[o + 2u] = p.z;
		}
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

	const size_t off = SkipMdlSkins (buf, size, 84u, h.nskins, h.sw * h.sh);
	if (off + static_cast<size_t> (h.nv) * 12u + static_cast<size_t> (h.nt) * 16u > size)
		return false;

	const uint8_t *st_ptr = buf + off;
	const uint8_t *tri_ptr = st_ptr + static_cast<size_t> (h.nv) * 12u;
	const size_t   frame_off = off + static_cast<size_t> (h.nv) * 12u + static_cast<size_t> (h.nt) * 16u;

	std::vector<MdlFrameSlice> frames;
	if (!ReadMdlFrames (buf, size, frame_off, h.nf, h.nv, h.scale, h.scale_org, frames) || frames.size () < 6u)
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
	if (next_ofs > size || ofs_tri + nt * 12u > size || ofs_xyz + static_cast<size_t> (nframes) * nv * 8u > size)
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
	out.pose_positions_xyz.resize (static_cast<size_t> (nframes) * total_verts * 3u);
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
				const size_t   o = (static_cast<size_t> (f) * total_verts + vb + v) * 3u;
				out.pose_positions_xyz[o + 0u] = ReadI16 (vp + 0u) * kMd3Scale;
				out.pose_positions_xyz[o + 1u] = ReadI16 (vp + 2u) * kMd3Scale;
				out.pose_positions_xyz[o + 2u] = ReadI16 (vp + 4u) * kMd3Scale;
			}
		}
	}
	return total_verts >= 12u;
}

// ============================================================================
// Quake Remaster MD5 Reference Library (for Tier-1 skeleton & weight transfer)
// ============================================================================

struct Md5WeightElem
{
	int   joint = 0;
	float bias = 0.0f;
	Vec3  pos {};
};

struct Md5HierarchyItem
{
	std::string name;
	int         parent = -1;
	int         flags = 0;
	int         start_idx = 0;
};

struct Md5RefModel
{
	std::string                            stem;
	std::vector<std::string>               joint_names;
	std::vector<int>                       joint_parents;
	std::vector<int>                       canon_joint_map;
	std::vector<std::vector<Md5WeightElem>> verts;
	uint32_t                               num_frames = 0u;
	std::vector<uint32_t>                  traj_frames;
	std::vector<float>                     traj_verts_xyz;
	std::vector<float>                     f0_verts_xyz;
};

bool IsFlashJointName (const std::string &name)
{
	if (StrContainsCI (name, "backweapon"))
		return false;
	return ContainsAnyCI (name, {"flame", "muzzle", "flash", "bolt_"});
}

bool IsWeaponJointName (const std::string &name)
{
	if (StrContainsCI (name, "backweapon") || IsFlashJointName (name))
		return false;
	return ContainsAnyCI (name, {"gun", "chainsaw", "sword", "axe", "hammer", "mallet", "mace", "spear", "lance",
	                             "halberd", "blaster", "rifle", "shotgun", "weapon"});
}

bool IsRollUpExtremityJointName (const std::string &name)
{
	if (IsFlashJointName (name) || IsWeaponJointName (name))
		return false;
	return ContainsAnyCI (name, {"hand", "wrist", "finger", "claw", "foot", "ankle", "toe", "hoof", "heel", "jaw",
	                             "headside", "face_", "ear_", "_ear", "skirt", "backpack", "stomach", "chunk",
	                             "shoulder", "clav", "collar", "_ik", "ik_", "target"});
}

void ComputeMd5WeaponRoots (const Md5RefModel &md5, std::vector<int> &weap_root)
{
	const int nj = static_cast<int> (md5.joint_names.size ());
	weap_root.assign (static_cast<size_t> (nj), -1);
	for (int j = 0; j < nj; j++)
	{
		if (IsWeaponJointName (md5.joint_names[j]))
		{
			const int p = md5.joint_parents[j];
			weap_root[j] = (p >= 0 && weap_root[p] >= 0) ? weap_root[p] : j;
		}
	}
	for (int pass = 0; pass < 4; pass++)
	{
		for (int j = 0; j < nj; j++)
		{
			const int  p = md5.joint_parents[j];
			const bool inherit = (weap_root[j] < 0 && p >= 0 && weap_root[p] >= 0);
			if (inherit && !IsFlashJointName (md5.joint_names[j]))
				weap_root[j] = weap_root[p];
		}
	}
}

void BuildMd5CanonJointMap (Md5RefModel &md5)
{
	const int nj = static_cast<int> (md5.joint_names.size ());
	md5.canon_joint_map.resize (static_cast<size_t> (nj), 0);
	std::vector<int> weap_root;
	ComputeMd5WeaponRoots (md5, weap_root);

	for (int j = 0; j < nj; j++)
	{
		if (IsFlashJointName (md5.joint_names[j]))
		{
			md5.canon_joint_map[j] = j;
			continue;
		}
		if (weap_root[j] >= 0)
		{
			md5.canon_joint_map[j] = weap_root[j];
			continue;
		}
		int cur = j;
		while (cur > 0 && IsRollUpExtremityJointName (md5.joint_names[cur]) && md5.joint_parents[cur] >= 0)
			cur = md5.joint_parents[cur];
		md5.canon_joint_map[j] = cur;
	}
}

std::string StripMd5Comment (const std::string &line)
{
	const size_t pos = line.find ("//");
	return (pos == std::string::npos) ? line : line.substr (0u, pos);
}

bool ParseQuotedTokenAndRest (const std::string &line, std::string &out_quoted, std::string &out_rest)
{
	const size_t q0 = line.find ('"');
	if (q0 == std::string::npos)
		return false;
	const size_t q1 = line.find ('"', q0 + 1u);
	if (q1 == std::string::npos)
		return false;
	out_quoted = line.substr (q0 + 1u, q1 - q0 - 1u);
	out_rest = line.substr (q1 + 1u);
	return true;
}

void ExtractFloatsFromText (const std::string &s, std::vector<float> &out)
{
	out.clear ();
	const char *p = s.c_str ();
	while (*p != '\0')
	{
		if ((*p >= '0' && *p <= '9') || *p == '-' || *p == '+' || *p == '.')
		{
			char       *endp = nullptr;
			const float val = std::strtof (p, &endp);
			if (endp != p)
			{
				out.push_back (val);
				p = endp;
				continue;
			}
		}
		++p;
	}
}

bool StartsMd5Block (const std::string &line, const char *kw)
{
	const size_t p = line.find (kw);
	return p != std::string::npos && line.find ('{', p) != std::string::npos;
}

void FlushMd5SubmeshVerts (const std::vector<std::pair<int, int>> &cur_verts,
                           const std::vector<Md5WeightElem> &cur_weights, Md5RefModel &out)
{
	for (const auto &[st, cnt] : cur_verts)
	{
		if (st < 0 || cnt <= 0)
			continue;
		std::vector<Md5WeightElem> vw;
		for (int k = 0; k < cnt; k++)
		{
			const size_t idx = static_cast<size_t> (st) + static_cast<size_t> (k);
			if (idx < cur_weights.size ())
				vw.push_back (cur_weights[idx]);
		}
		if (!vw.empty ())
			out.verts.push_back (std::move (vw));
	}
}

void ParseMd5JointLine (const std::string &line, std::vector<float> &nums, Md5RefModel &out)
{
	std::string jname, rest;
	if (!ParseQuotedTokenAndRest (line, jname, rest))
		return;
	ExtractFloatsFromText (rest, nums);
	if (!nums.empty ())
	{
		out.joint_names.push_back (jname);
		out.joint_parents.push_back (static_cast<int> (std::lround (nums[0])));
	}
}

void ParseMd5MeshElemLine (const std::string &line, std::vector<float> &nums,
                           std::vector<std::pair<int, int>> &cur_verts, std::vector<Md5WeightElem> &cur_weights)
{
	ExtractFloatsFromText (line, nums);
	if (line.find ("vert ") != std::string::npos && nums.size () >= 5u)
		cur_verts.emplace_back (static_cast<int> (nums[3]), static_cast<int> (nums[4]));
	else if (line.find ("weight ") != std::string::npos && nums.size () >= 6u)
		cur_weights.push_back ({static_cast<int> (nums[1]), nums[2], {nums[3], nums[4], nums[5]}});
}

bool ParseMd5MeshText (const std::string &txt, Md5RefModel &out)
{
	std::istringstream               iss (txt);
	std::string                      raw_line;
	bool                             in_joints = false, in_mesh = false;
	std::vector<std::pair<int, int>> cur_verts;
	std::vector<Md5WeightElem>       cur_weights;
	std::vector<float>               nums;

	while (std::getline (iss, raw_line))
	{
		const std::string line = StripMd5Comment (raw_line);
		if (StartsMd5Block (line, "joints"))
			in_joints = true;
		else if (StartsMd5Block (line, "mesh"))
		{
			in_mesh = true;
			cur_verts.clear ();
			cur_weights.clear ();
		}
		else if (line.find ('}') != std::string::npos)
		{
			if (in_mesh)
				FlushMd5SubmeshVerts (cur_verts, cur_weights, out);
			in_joints = false;
			in_mesh = false;
		}
		else if (in_joints)
			ParseMd5JointLine (line, nums, out);
		else if (in_mesh)
			ParseMd5MeshElemLine (line, nums, cur_verts, cur_weights);
	}
	return !out.joint_names.empty () && !out.verts.empty ();
}

void DecodeMd5JointDof (const Md5HierarchyItem &h, const std::array<float, 6> &base_j, const std::vector<float> &fvals,
                        float out_dof[6])
{
	for (int c = 0; c < 6; c++)
		out_dof[c] = base_j[static_cast<size_t> (c)];
	int k = h.start_idx;
	for (int c = 0; c < 6; c++)
	{
		if ((h.flags & (1 << c)) != 0 && k >= 0 && static_cast<size_t> (k) < fvals.size ())
			out_dof[c] = fvals[static_cast<size_t> (k++)];
	}
}

void EvalMd5FrameSkeleton (const std::vector<Md5HierarchyItem> &hier, const std::vector<std::array<float, 6>> &base,
                           const std::vector<float> &fvals, std::vector<std::pair<Vec3, Quat>> &out_sk)
{
	const size_t nj = hier.size ();
	out_sk.resize (nj);
	for (size_t i = 0u; i < nj; i++)
	{
		float dof[6] {};
		DecodeMd5JointDof (hier[i], base[i], fvals, dof);
		Quat q = CompleteMd5Quat (dof[3], dof[4], dof[5]);
		Vec3 pos {dof[0], dof[1], dof[2]};
		if (hier[i].parent >= 0 && static_cast<size_t> (hier[i].parent) < i)
		{
			const auto &[ppos, pq] = out_sk[static_cast<size_t> (hier[i].parent)];
			pos = ppos + QuatRotate (pq, pos);
			q = QuatMul (pq, q);
		}
		out_sk[i] = {pos, q};
	}
}

void SkinMd5VertsForFrame (const Md5RefModel &md5, const std::vector<std::pair<Vec3, Quat>> &sk, float *out_xyz)
{
	for (size_t vi = 0u; vi < md5.verts.size (); vi++)
	{
		Vec3 sum {};
		for (const Md5WeightElem &w : md5.verts[vi])
		{
			if (w.joint >= 0 && static_cast<size_t> (w.joint) < sk.size ())
			{
				const auto &[jp, jq] = sk[static_cast<size_t> (w.joint)];
				sum = sum + (jp + QuatRotate (jq, w.pos)) * w.bias;
			}
		}
		out_xyz[vi * 3u + 0u] = sum.x;
		out_xyz[vi * 3u + 1u] = sum.y;
		out_xyz[vi * 3u + 2u] = sum.z;
	}
}

void ParseMd5AnimSectionLine (int section, const std::string &line, std::vector<float> &nums,
                              std::vector<Md5HierarchyItem> &out_hier, std::vector<std::array<float, 6>> &out_base,
                              std::vector<float> &cur_frame)
{
	if (section == 1)
	{
		std::string jname, rest;
		if (ParseQuotedTokenAndRest (line, jname, rest))
		{
			ExtractFloatsFromText (rest, nums);
			if (nums.size () >= 3u)
				out_hier.push_back (
				    {jname, static_cast<int> (nums[0]), static_cast<int> (nums[1]), static_cast<int> (nums[2])});
		}
	}
	else if (section == 2)
	{
		ExtractFloatsFromText (line, nums);
		if (nums.size () == 6u)
			out_base.push_back ({nums[0], nums[1], nums[2], nums[3], nums[4], nums[5]});
	}
	else if (section == 3)
	{
		ExtractFloatsFromText (line, nums);
		cur_frame.insert (cur_frame.end (), nums.begin (), nums.end ());
	}
}

bool ParseMd5AnimBlocks (const std::string &txt, uint32_t &out_nf, std::vector<Md5HierarchyItem> &out_hier,
                         std::vector<std::array<float, 6>> &out_base, std::vector<std::vector<float>> &out_frames)
{
	std::istringstream iss (txt);
	std::string        raw_line;
	int                section = 0;
	std::vector<float> nums, cur_frame;

	while (std::getline (iss, raw_line))
	{
		const std::string line = StripMd5Comment (raw_line);
		if (line.find ("numFrames") != std::string::npos)
		{
			ExtractFloatsFromText (line, nums);
			if (!nums.empty ())
				out_nf = static_cast<uint32_t> (nums[0]);
		}
		else if (StartsMd5Block (line, "hierarchy"))
			section = 1;
		else if (StartsMd5Block (line, "baseframe"))
			section = 2;
		else if (StartsMd5Block (line, "frame "))
		{
			section = 3;
			cur_frame.clear ();
		}
		else if (line.find ('}') != std::string::npos)
		{
			if (section == 3)
				out_frames.push_back (cur_frame);
			section = 0;
		}
		else if (section != 0)
			ParseMd5AnimSectionLine (section, line, nums, out_hier, out_base, cur_frame);
	}
	return out_nf > 0u && !out_hier.empty () && out_base.size () == out_hier.size () && !out_frames.empty ();
}

void DisambiguateUnsidedMd5Joints (const std::vector<std::pair<Vec3, Quat>> &sk0,
                                   std::vector<std::string> &joint_names)
{
	static const std::initializer_list<const char *> kUnsided = {"upper_leg", "lower_leg", "foot", "upper_arm",
	                                                             "lower_arm"};
	for (size_t j = 0u; j < joint_names.size (); j++)
	{
		const std::string low = NormalizeLower (joint_names[j]);
		if (low == "lower_leg_l.001")
		{
			joint_names[j] = "upper_leg_L";
			continue;
		}
		for (const char *tok : kUnsided)
		{
			if (low == tok)
			{
				joint_names[j] += (sk0[j].first.y < 0.0f) ? "_R" : "_L";
				break;
			}
		}
	}
}

void BuildMd5TrajectorySamples (const std::vector<std::vector<std::pair<Vec3, Quat>>> &all_sk, Md5RefModel &out)
{
	out.f0_verts_xyz.resize (out.verts.size () * 3u);
	SkinMd5VertsForFrame (out, all_sk[0], out.f0_verts_xyz.data ());

	for (int s = 0; s < 16; s++)
	{
		const uint32_t f = (out.num_frames > 1u) ? static_cast<uint32_t> ((s * (out.num_frames - 1u)) / 15u) : 0u;
		if (out.traj_frames.empty () || out.traj_frames.back () != f)
			out.traj_frames.push_back (f);
	}
	out.traj_verts_xyz.resize (out.traj_frames.size () * out.verts.size () * 3u);
	for (size_t ti = 0u; ti < out.traj_frames.size (); ti++)
		SkinMd5VertsForFrame (out, all_sk[out.traj_frames[ti]], out.traj_verts_xyz.data () + ti * out.verts.size () * 3u);
}

bool FinalizeMd5RefModel (const std::string &stem, const std::string &mesh_txt, const std::string &anim_txt,
                          Md5RefModel &out)
{
	out = {};
	out.stem = stem;
	if (!ParseMd5MeshText (mesh_txt, out))
		return false;

	std::vector<Md5HierarchyItem>     hier;
	std::vector<std::array<float, 6>> base;
	std::vector<std::vector<float>>   frames;
	if (!ParseMd5AnimBlocks (anim_txt, out.num_frames, hier, base, frames) || hier.size () != out.joint_names.size ())
		return false;

	out.num_frames = static_cast<uint32_t> (frames.size ());
	std::vector<std::vector<std::pair<Vec3, Quat>>> all_sk (out.num_frames);
	for (uint32_t f = 0u; f < out.num_frames; f++)
		EvalMd5FrameSkeleton (hier, base, frames[f], all_sk[f]);

	DisambiguateUnsidedMd5Joints (all_sk[0], out.joint_names);
	BuildMd5CanonJointMap (out);
	BuildMd5TrajectorySamples (all_sk, out);
	return true;
}

using Md5Library = std::unordered_map<std::string, Md5RefModel>;

void LoadMd5RefsFromDirectory (const fs::path &dir, Md5Library &lib)
{
	if (!fs::is_directory (dir))
		return;
	for (const auto &entry : fs::directory_iterator (dir))
	{
		if (!entry.is_regular_file () || NormalizeLower (entry.path ().extension ().string ()) != ".md5mesh")
			continue;
		const std::string stem = NormalizeLower (entry.path ().stem ().string ());
		const fs::path    anim_p = entry.path ().parent_path () / (entry.path ().stem ().string () + ".md5anim");
		if (!fs::is_regular_file (anim_p))
			continue;
		std::ifstream     fm (entry.path ()), fa (anim_p);
		std::stringstream sm, sa;
		sm << fm.rdbuf ();
		sa << fa.rdbuf ();
		Md5RefModel md5;
		if (FinalizeMd5RefModel (stem, sm.str (), sa.str (), md5))
			lib[stem] = std::move (md5);
	}
}

void LoadMd5RefsFromPak (const fs::path &pak_path, Md5Library &lib)
{
	std::ifstream f (pak_path, std::ios::binary);
	uint8_t       hdr[12] {};
	if (!f.good () || !f.read (reinterpret_cast<char *> (hdr), 12) || std::memcmp (hdr, "PACK", 4) != 0)
		return;

	const uint32_t       dir_ofs = ReadU32 (hdr + 4u);
	const uint32_t       dir_len = ReadU32 (hdr + 8u);
	std::vector<uint8_t> dir (dir_len);
	f.seekg (dir_ofs);
	f.read (reinterpret_cast<char *> (dir.data ()), dir_len);

	std::unordered_map<std::string, std::string> meshes, anims;
	for (uint32_t i = 0u; i < dir_len / 64u; i++)
	{
		const uint8_t *rec = dir.data () + static_cast<size_t> (i) * 64u;
		char           name[57] {};
		std::memcpy (name, rec, 56u);
		const std::string low = NormalizeLower (name);
		if (!low.starts_with ("progs/") || (!low.ends_with (".md5mesh") && !low.ends_with (".md5anim")))
			continue;
		const uint32_t pos = ReadU32 (rec + 56u);
		const uint32_t sz = ReadU32 (rec + 60u);
		if (sz == 0u || sz > 32u * 1024u * 1024u)
			continue;
		std::string txt (sz, '\0');
		f.seekg (pos);
		f.read (txt.data (), sz);
		if (low.ends_with (".md5mesh"))
			meshes[ExtractStem (low)] = std::move (txt);
		else
			anims[ExtractStem (low)] = std::move (txt);
	}
	for (const auto &[stem, mtxt] : meshes)
	{
		const auto  it = anims.find (stem);
		Md5RefModel md5;
		if (it != anims.end () && FinalizeMd5RefModel (stem, mtxt, it->second, md5))
			lib[stem] = std::move (md5);
	}
}

// ============================================================================
// Quake Monster Name Rules & Baker Bridge -> SDK QR_RigBaker_Bake
// ============================================================================

qr_rig_archetype_t ClassifyQuakeArchetype (const std::string &stem)
{
	const std::string low = NormalizeLower (stem);
	if (low.starts_with ("eel") || low.starts_with ("mon_eel") || ContainsAnyCI (low, {"snake", "worm"}))
		return QR_RIG_ARCHETYPE_SERPENT;
	if (ContainsAnyCI (low, {"spider", "steelclaw", "scorpion", "scor", "voreling", "swampling"}))
		return QR_RIG_ARCHETYPE_ARACHNID;
	if (ContainsAnyCI (low, {"wrath", "wraith", "gargoyle", "gaunt", "wizard", "jim", "lostsoul", "centurion", "floyd"}))
		return QR_RIG_ARCHETYPE_FLYER;
	if (ContainsAnyCI (low, {"dog", "hound", "wolf", "boar"}))
		return QR_RIG_ARCHETYPE_QUADRUPED;
	return QR_RIG_ARCHETYPE_AUTO;
}

std::string LookupCandidateMd5Stem (const std::string &mdl_stem)
{
	std::string s = NormalizeLower (mdl_stem);
	if (s.starts_with ("mon_"))
		s = s.substr (4u);

	static const std::pair<const char *, const char *> kFamilyMap[] = {
		{"demon", "demon"},       {"dog", "dog"},          {"enforcer", "enforcer"}, {"deflector", "enforcer"},
		{"fumigator", "enforcer"}, {"pyro", "enforcer"},   {"fish", "fish"},         {"hknight", "hknight"},
		{"dguardq", "hknight"},   {"dlord", "hknight"},    {"dknight", "hknight"},   {"dprince", "hknight"},
		{"dguard", "hknight"},    {"dfury", "hknight"},    {"knight", "knight"},     {"zombiek", "knight"},
		{"ogre", "ogre"},         {"hogre", "ogre"},       {"hogremac", "ogre"},     {"shalrath", "shalrath"},
		{"shambler", "shambler"}, {"soldier", "soldier"},  {"wizard", "wizard"},     {"zombie", "zombie"},
		{"mummy", "zombie"},
	};
	for (const auto &[key, target] : kFamilyMap)
	{
		if (s == key)
			return target;
	}
	return s;
}

bool WriteSerializedRigToDisk (const LoadedModel &m, const qr_rig_t *rig, const fs::path &out_dir)
{
	uint8_t *blob = nullptr;
	size_t   blob_sz = 0u;
	if (!QR_Rig_Serialize (rig, &blob, &blob_sz))
		return false;

	char fname[256];
	std::snprintf (fname, sizeof (fname), "%s_%016llx.qrig", m.stem.c_str (),
	               static_cast<unsigned long long> (rig->mesh_topology_hash));
	const fs::path out_path = out_dir / fname;
	std::ofstream  os (out_path, std::ios::binary);
	os.write (reinterpret_cast<const char *> (blob), static_cast<std::streamsize> (blob_sz));
	const bool ok = os.good ();

	if (ok)
	{
		uint32_t sev_n = 0u;
		for (uint32_t p = 0u; p < rig->num_parts; p++)
			sev_n += (rig->parts[p].severable != 0u) ? 1u : 0u;
		std::cout << "Baked " << m.qpath << " -> " << out_path.filename ().string () << " (" << rig->num_parts
		          << " parts, " << sev_n << " severable, " << rig->num_poses << " poses, " << rig->num_vbo_verts
		          << " verts, " << blob_sz << " B)\n";
	}
	QR_Rig_FreeBuffer (blob);
	return ok;
}

bool BuildAndWriteQrig (const LoadedModel &m, const Md5Library &md5_lib, const fs::path &out_dir)
{
	std::vector<const char *>          pose_name_ptrs (m.num_poses);
	std::vector<qr_rig_bake_surface_t> bake_surfs (m.surfaces.size ());
	for (uint32_t f = 0u; f < m.num_poses; f++)
		pose_name_ptrs[f] = m.pose_names[f].c_str ();
	for (size_t s = 0u; s < m.surfaces.size (); s++)
	{
		bake_surfs[s] = {m.surfaces[s].first_vert, m.surfaces[s].num_verts,
		                 static_cast<uint32_t> (m.surfaces[s].indices.size ()), m.surfaces[s].indices.data ()};
	}

	uint32_t flags = QR_RIG_BAKE_DETECT_WEAPONS | QR_RIG_BAKE_ALLOW_TRAJ_SYNC;
	if (!StrContainsCI (m.stem, "shambler"))
		flags |= QR_RIG_BAKE_REFINE_HEAD_NECK;

	const qr_rig_bake_mesh_t bmesh = {
		m.num_vbo_verts,
		m.num_poses,
		m.pose_positions_xyz.data (),
		pose_name_ptrs.data (),
		static_cast<uint32_t> (bake_surfs.size ()),
		bake_surfs.data (),
		ClassifyQuakeArchetype (m.stem),
		flags,
		-1,
	};

	const std::string                     cand = LookupCandidateMd5Stem (m.stem);
	const auto                            it = md5_lib.find (cand);
	std::vector<const char *>             ref_jnames;
	std::vector<qr_rig_bake_ref_vert_t>   ref_verts;
	std::vector<qr_rig_bake_ref_weight_t> ref_weights;
	qr_rig_bake_ref_t                     ref_desc {};
	const qr_rig_bake_ref_t              *ref_ptr = nullptr;
	if (it != md5_lib.end ())
	{
		const Md5RefModel &md5 = it->second;
		ref_jnames.reserve (md5.joint_names.size ());
		for (const std::string &jn : md5.joint_names)
			ref_jnames.push_back (jn.c_str ());
		ref_verts.reserve (md5.verts.size ());
		for (const auto &vw : md5.verts)
		{
			const uint32_t fw = static_cast<uint32_t> (ref_weights.size ());
			for (const Md5WeightElem &we : vw)
			{
				const int cj = (we.joint >= 0 && static_cast<size_t> (we.joint) < md5.canon_joint_map.size ())
				                   ? md5.canon_joint_map[static_cast<size_t> (we.joint)]
				                   : 0;
				ref_weights.push_back ({cj, we.bias});
			}
			ref_verts.push_back ({fw, static_cast<uint32_t> (vw.size ())});
		}

		ref_desc.num_joints = static_cast<uint32_t> (md5.joint_names.size ());
		ref_desc.joint_names = ref_jnames.data ();
		ref_desc.joint_parents = md5.joint_parents.data ();
		ref_desc.num_verts = static_cast<uint32_t> (ref_verts.size ());
		ref_desc.verts = ref_verts.data ();
		ref_desc.weights = ref_weights.data ();
		ref_desc.num_weights = static_cast<uint32_t> (ref_weights.size ());
		ref_desc.f0_positions_xyz = md5.f0_verts_xyz.data ();
		ref_desc.num_traj_frames = static_cast<uint32_t> (md5.traj_frames.size ());
		ref_desc.traj_frame_indices = md5.traj_frames.data ();
		ref_desc.traj_positions_xyz = md5.traj_verts_xyz.data ();
		ref_desc.max_f0_nn_dist = 3.60f;
		ref_desc.max_traj_nn_dist = 3.65f;
		ref_desc.allow_pose_count_mismatch =
		    (m.stem == "mon_dog" || m.stem == "mon_fish" || m.stem == "zombie") ? 1 : 0;
		ref_desc.ref_num_frames = md5.num_frames;
		ref_ptr = &ref_desc;
	}

	qr_rig_t *rig = QR_RigBaker_Bake (&bmesh, ref_ptr);
	if (!rig)
		return false;

	QR_Rig_ApplyQuakeRules (rig, m.qpath.c_str ());
	const bool ok = WriteSerializedRigToDisk (m, rig, out_dir);
	QR_Rig_Free (rig);
	return ok;
}

bool ProcessModelBytes (const std::string &qpath, const std::vector<uint8_t> &bytes, const Md5Library &md5_lib,
                        const fs::path &out_dir)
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
	return BuildAndWriteQrig (m, md5_lib, out_dir);
}

int ProcessPakFile (const fs::path &pak_path, const Md5Library &md5_lib, const fs::path &out_dir,
                    std::unordered_map<std::string, int> &seen_qpaths)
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
		if (!low.starts_with ("progs/") || (!low.ends_with (".mdl") && !low.ends_with (".md3")) || seen_qpaths[low] > 0)
			continue;

		const uint32_t pos = ReadU32 (rec + 56u);
		const uint32_t sz = ReadU32 (rec + 60u);
		if (sz < 84u || sz > 32u * 1024u * 1024u)
			continue;
		std::vector<uint8_t> bytes (sz);
		f.seekg (pos);
		f.read (reinterpret_cast<char *> (bytes.data ()), sz);
		if (f.good () && ProcessModelBytes (low, bytes, md5_lib, out_dir))
		{
			seen_qpaths[low] = 1;
			baked++;
		}
	}
	return baked;
}

struct BakerArgs
{
	fs::path              out_dir = "gfx/rigs";
	std::vector<fs::path> paks;
	std::vector<fs::path> models;
	std::vector<fs::path> md5_paks;
	std::vector<fs::path> md5_dirs;
};

BakerArgs ParseBakerArgs (int argc, char **argv)
{
	BakerArgs args;
	for (int i = 1; i < argc; i++)
	{
		const std::string arg = argv[i];
		if (arg == "--out-dir" && i + 1 < argc)
			args.out_dir = argv[++i];
		else if (arg == "--pak" && i + 1 < argc)
			args.paks.emplace_back (argv[++i]);
		else if (arg == "--model" && i + 1 < argc)
			args.models.emplace_back (argv[++i]);
		else if (arg == "--md5-pak" && i + 1 < argc)
			args.md5_paks.emplace_back (argv[++i]);
		else if (arg == "--md5-dir" && i + 1 < argc)
			args.md5_dirs.emplace_back (argv[++i]);
	}
	return args;
}

} // namespace

int main (int argc, char **argv)
{
	const BakerArgs args = ParseBakerArgs (argc, argv);
	fs::create_directories (args.out_dir);
	QR_MonsterRules_InitDefaults ();

	Md5Library md5_lib;
	for (const fs::path &mpak : args.md5_paks)
		LoadMd5RefsFromPak (mpak, md5_lib);
	for (const fs::path &mdir : args.md5_dirs)
		LoadMd5RefsFromDirectory (mdir, md5_lib);

	std::unordered_map<std::string, int> seen_qpaths;
	int                                  baked = 0;
	for (const fs::path &p : args.paks)
		baked += ProcessPakFile (p, md5_lib, args.out_dir, seen_qpaths);

	for (const fs::path &mp : args.models)
	{
		const std::string qpath = NormalizeLower ("progs/" + mp.filename ().string ());
		if (seen_qpaths[qpath] > 0)
			continue;
		std::ifstream f (mp, std::ios::binary | std::ios::ate);
		if (!f.good ())
			continue;
		const std::streamsize sz = f.tellg ();
		f.seekg (0);
		std::vector<uint8_t> bytes (static_cast<size_t> (sz));
		f.read (reinterpret_cast<char *> (bytes.data ()), sz);
		if (ProcessModelBytes (qpath, bytes, md5_lib, args.out_dir))
		{
			seen_qpaths[qpath] = 1;
			baked++;
		}
	}

	QR_MonsterRules_Shutdown ();
	std::cout << "qrig_baker finished: " << baked << " monster rig(s) written to " << args.out_dir << " ("
	          << md5_lib.size () << " MD5 ref(s) loaded)\n";
	return 0;
}
