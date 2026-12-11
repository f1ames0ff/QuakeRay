/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers
Copyright (C) 2016 Axel Gneiting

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

#include "quakedef.h"
#include "gl_heap.h"
#include "r_pinned_nails.h"
#include "r_fluid_fx.h"
#include "rt_effects.h"

extern cvar_t r_smoke;
extern cvar_t r_particles_overflow;

#define MAX_PARTICLES \
	16384 // default max # of particles at one
	      //  time
#define ABSOLUTE_MIN_PARTICLES \
	512 // no fewer than this no matter what's
	    //  on the command line

int ramp1[8] = {0x6f, 0x6d, 0x6b, 0x69, 0x67, 0x65, 0x63, 0x61};
int ramp2[8] = {0x6f, 0x6e, 0x6d, 0x6c, 0x6b, 0x6a, 0x68, 0x66};
int ramp3[8] = {0x6d, 0x6b, 6, 5, 4, 3};

particle_t *active_particles, *free_particles, *particles;

vec3_t r_pright, r_pup, r_ppn;

int r_numparticles;

gltexture_t *particletexture1, *particletexture2, *particletexture3, *particletexture4; // johnfitz

cvar_t r_particles = {"r_particles", "2", CVAR_ARCHIVE};         // johnfitz
cvar_t new_particles = {"new_particles", "1", CVAR_ARCHIVE};
cvar_t new_blood = {"new_blood", "2", CVAR_ARCHIVE};
// cvar_t r_quadparticles = {"r_quadparticles", "1", CVAR_ARCHIVE}; // johnfitz
cvar_t r_particle_lighting = {"r_particle_lighting", "1", CVAR_ARCHIVE};
cvar_t r_particle_light_gain = {"r_particle_light_gain", "1", CVAR_ARCHIVE};
cvar_t r_particle_light_direct = {"r_particle_light_direct", "1", CVAR_ARCHIVE};
cvar_t r_particle_light_floor = {"r_particle_light_floor", "0.001", CVAR_ARCHIVE};
cvar_t r_particle_light_debug = {"r_particle_light_debug", "0", CVAR_NONE};
cvar_t r_particles_points = {"r_particles_points", "1", CVAR_ARCHIVE};
cvar_t r_particle_explosion_radius = {"r_particle_explosion_radius", "256", CVAR_ARCHIVE};

#define QUAD_PARTICLES 0
static uint32_t *quadindices = NULL;

#define RT_EXPLOSION_GLOW_SLOTS 8
#define RT_EXPLOSION_GLOW_LIFE  5.0f

static vec3_t rt_explosion_glow_org[RT_EXPLOSION_GLOW_SLOTS];
static float  rt_explosion_glow_end[RT_EXPLOSION_GLOW_SLOTS];
static float  rt_explosion_glow_max_end;
static int    rt_explosion_glow_next;

void RT_ExplosionGlowAdd (const vec3_t org)
{
	const int   slot = rt_explosion_glow_next++ % RT_EXPLOSION_GLOW_SLOTS;
	const float end = (float)cl.time + RT_EXPLOSION_GLOW_LIFE;

	VectorCopy (org, rt_explosion_glow_org[slot]);
	rt_explosion_glow_end[slot] = end;
	if (end > rt_explosion_glow_max_end)
		rt_explosion_glow_max_end = end;
}

qboolean RT_ExplosionGlowAt (const vec3_t pos, float *pIntensity)
{
	const float radius = r_particle_explosion_radius.value;
	float       best   = 0.0f;

	if (radius <= 0.0f || (float)cl.time >= rt_explosion_glow_max_end)
		return false;

	for (int i = 0; i < RT_EXPLOSION_GLOW_SLOTS; i++)
	{
		float       dx, dy, dz, t;

		if (rt_explosion_glow_end[i] <= cl.time)
			continue;

		dx = pos[0] - rt_explosion_glow_org[i][0];
		dy = pos[1] - rt_explosion_glow_org[i][1];
		dz = pos[2] - rt_explosion_glow_org[i][2];
		t  = 1.0f - sqrt (dx * dx + dy * dy + dz * dz) / radius;

		if (t > 0.0f && t * t > best)
			best = t * t;
	}

	if (best <= 0.0f)
		return false;

	*pIntensity = best;
	return true;
}

extern cvar_t r_showtris;

/*
===============
R_ParticleTextureLookup -- johnfitz -- generate nice antialiased 32x32 circle for particles
===============
*/
int R_ParticleTextureLookup (int x, int y, int sharpness)
{
	int r; // distance from point x,y to circle origin, squared
	int a; // alpha value to return

	x -= 16;
	y -= 16;
	r = x * x + y * y;
	r = r > 255 ? 255 : r;
	a = sharpness * (255 - r);
	a = q_min (a, 255);
	return a;
}

/*
===============
R_InitParticleTextures -- johnfitz -- rewritten
===============
*/
void R_InitParticleTextures (void)
{
	int         x, y;
	static byte particle1_data[64 * 64 * 4];
	static byte particle2_data[2 * 2 * 4];
	static byte particle3_data[64 * 64 * 4];
	byte       *dst;

	// particle texture 1 -- circle
	dst = particle1_data;
	for (x = 0; x < 64; x++)
		for (y = 0; y < 64; y++)
		{
			*dst++ = 255;
			*dst++ = 255;
			*dst++ = 255;
			*dst++ = R_ParticleTextureLookup (x, y, 8);
		}
	particletexture1 = TexMgr_LoadImage (
		NULL,
		NULL, "particle1", 64, 64, SRC_RGBA, particle1_data, "", (src_offset_t)particle1_data, TEXPREF_PERSIST | TEXPREF_ALPHA | TEXPREF_LINEAR);

	// particle texture 2 -- square
	dst = particle2_data;
	for (x = 0; x < 2; x++)
		for (y = 0; y < 2; y++)
		{
			*dst++ = 255;
			*dst++ = 255;
			*dst++ = 255;
			*dst++ = x || y ? 0 : 255;
		}
	particletexture2 = TexMgr_LoadImage (
		NULL,
		NULL, "particle2", 2, 2, SRC_RGBA, particle2_data, "", (src_offset_t)particle2_data, TEXPREF_PERSIST | TEXPREF_ALPHA | TEXPREF_NEAREST);

	// particle texture 3 -- blob
	dst = particle3_data;
	for (x = 0; x < 64; x++)
		for (y = 0; y < 64; y++)
		{
			*dst++ = 255;
			*dst++ = 255;
			*dst++ = 255;
			*dst++ = R_ParticleTextureLookup (x, y, 2);
		}
	particletexture3 = TexMgr_LoadImage (
		NULL,
		NULL, "particle3", 64, 64, SRC_RGBA, particle3_data, "", (src_offset_t)particle3_data, TEXPREF_PERSIST | TEXPREF_ALPHA | TEXPREF_LINEAR);

	R_GpuParticles_InitImpactDecals ();
}

/*
===============
R_SetParticleTexture_f -- johnfitz
===============
*/
static const gltexture_t *GetParticleTexture (float *out_texturescalefactor)
{
	switch (CVAR_TO_INT32(r_particles))
	{
	case 0:
		*out_texturescalefactor = 1.0f;
		return NULL;
	case 2:
		*out_texturescalefactor = 1.0f;
		return particletexture2;
	default:
		*out_texturescalefactor = 1.27f;
		return particletexture1;
//	case 3:
//		*out_texturescalefactor  = 1.5;
//		return particletexture3;
	}
}

/*
===============
R_InitParticleIndexBuffer
===============
*/
void R_InitParticleIndexBuffer (void)
{
#if QUAD_PARTICLES
	quadindices = Mem_Alloc (r_numparticles * sizeof (uint32_t) * 6); // 6 indices per particle quad

	for (int i = 0; i < r_numparticles; ++i)
	{
		quadindices[i * 6 + 0] = i * 4 + 0;
		quadindices[i * 6 + 1] = i * 4 + 1;
		quadindices[i * 6 + 2] = i * 4 + 2;
		quadindices[i * 6 + 3] = i * 4 + 0;
		quadindices[i * 6 + 4] = i * 4 + 2;
		quadindices[i * 6 + 5] = i * 4 + 3;
	}
#endif
}

/*
===============
R_InitParticles
===============
*/
void R_InitParticles (void)
{
	int i;

	i = COM_CheckParm ("-particles");

	if (i)
	{
		r_numparticles = (int)(atoi (com_argv[i + 1]));
		if (r_numparticles < ABSOLUTE_MIN_PARTICLES)
			r_numparticles = ABSOLUTE_MIN_PARTICLES;
	}
	else
	{
		r_numparticles = MAX_PARTICLES;
	}

	particles = (particle_t *)Mem_Alloc (r_numparticles * sizeof (particle_t));

	Cvar_RegisterVariable (&r_particles); // johnfitz
	Cvar_RegisterVariable (&new_particles);
	Cvar_RegisterVariable (&new_blood);
	// Cvar_RegisterVariable (&r_quadparticles); // johnfitz
	Cvar_RegisterVariable (&r_particle_lighting);
	Cvar_RegisterVariable (&r_particle_light_gain);
	Cvar_RegisterVariable (&r_particle_light_direct);
	Cvar_RegisterVariable (&r_particle_light_floor);
	Cvar_RegisterVariable (&r_particle_light_debug);
	Cvar_RegisterVariable (&r_particles_points);
	Cvar_RegisterVariable (&r_particle_explosion_radius);

	R_InitParticleTextures (); // johnfitz
	R_InitParticleIndexBuffer ();
}

static double rt_particle_pool_warn_time;

static void R_ClassicParticleOverflow (void)
{
	const double now = Sys_DoubleTime ();

	if (rt_particle_pool_warn_time != 0.0 && now - rt_particle_pool_warn_time < 5.0)
		return;

	rt_particle_pool_warn_time = now;
	Con_DWarning ("Particles: classic pool of %i exhausted, %i dropped, overflow %s\n",
		r_numparticles, rt_particles_dropped, CVAR_TO_BOOL (r_particles_overflow) ? "on" : "off");
}

static particle_t *R_NewClassicParticle (int wanted)
{
	particle_t *p, *prev;

	if (free_particles)
	{
		p = free_particles;
		free_particles = p->next;
	}
	else if (CVAR_TO_BOOL (r_particles_overflow) && active_particles)
	{
		prev = NULL;
		for (p = active_particles; p->next; p = p->next)
			prev = p;

		if (prev)
			prev->next = NULL;
		else
			active_particles = NULL;

		rt_particles_dropped++;
		R_ClassicParticleOverflow ();
	}
	else
	{
		rt_particles_dropped += wanted;
		R_ClassicParticleOverflow ();
		return NULL;
	}

	p->next = active_particles;
	active_particles = p;
	return p;
}

/*
===============
R_EntityParticles
===============
*/
#define NUMVERTEXNORMALS 162
extern float r_avertexnormals[NUMVERTEXNORMALS][3];
vec3_t       avelocities[NUMVERTEXNORMALS];
float        beamlength = 16;
vec3_t       avelocity = {23, 7, 3};
float        partstep = 0.01;
float        timescale = 0.01;

void R_EntityParticles (entity_t *ent)
{
	int         i;
	particle_t *p;
	float       angle;
	float       sp, sy, cp, cy;
	//	float		sr, cr;
	//	int		count;
	vec3_t      forward;
	float       dist;

	dist = 64;
	//	count = 50;

	if (!avelocities[0][0])
	{
		for (i = 0; i < NUMVERTEXNORMALS; i++)
		{
			avelocities[i][0] = (rand () & 255) * 0.01;
			avelocities[i][1] = (rand () & 255) * 0.01;
			avelocities[i][2] = (rand () & 255) * 0.01;
		}
	}

	for (i = 0; i < NUMVERTEXNORMALS; i++)
	{
		angle = cl.time * avelocities[i][0];
		sy = sin (angle);
		cy = cos (angle);
		angle = cl.time * avelocities[i][1];
		sp = sin (angle);
		cp = cos (angle);
		angle = cl.time * avelocities[i][2];
		//	sr = sin(angle);
		//	cr = cos(angle);

		forward[0] = cp * cy;
		forward[1] = cp * sy;
		forward[2] = -sp;

		p = R_NewClassicParticle (NUMVERTEXNORMALS - i);
		if (!p)
			return;

		p->die = cl.time + 0.01;
		p->color = 0x6f;
		p->type = pt_explode;

		p->org[0] = ent->origin[0] + r_avertexnormals[i][0] * dist + forward[0] * beamlength;
		p->org[1] = ent->origin[1] + r_avertexnormals[i][1] * dist + forward[1] * beamlength;
		p->org[2] = ent->origin[2] + r_avertexnormals[i][2] * dist + forward[2] * beamlength;
	}
}

/*
===============
R_ClearParticles
===============
*/
void R_ClearParticles (void)
{
	int i;

	free_particles = &particles[0];
	active_particles = NULL;

	for (i = 0; i < r_numparticles; i++)
		particles[i].next = &particles[i + 1];
	particles[r_numparticles - 1].next = NULL;

	for (i = 0; i < RT_EXPLOSION_GLOW_SLOTS; i++)
		rt_explosion_glow_end[i] = 0.0f;
	rt_explosion_glow_max_end = 0.0f;

	R_GpuParticles_Clear ();
}

/*
===============
R_ReadPointFile_f
===============
*/
void R_ReadPointFile_f (void)
{
	FILE       *f;
	vec3_t      org;
	int         r;
	int         c;
	particle_t *p;
	char        name[MAX_QPATH];

	if (cls.state != ca_connected)
		return; // need an active map.

	q_snprintf (name, sizeof (name), "maps/%s.pts", cl.mapname);

	COM_FOpenFile (name, &f, NULL);
	if (!f)
	{
		Con_Printf ("couldn't open %s\n", name);
		return;
	}

	Con_Printf ("Reading %s...\n", name);
	c = 0;
	org[0] = org[1] = org[2] = 0; // silence pesky compiler warnings
	for (;;)
	{
		r = fscanf (f, "%f %f %f\n", &org[0], &org[1], &org[2]);
		if (r != 3)
			break;
		c++;

		p = R_NewClassicParticle (1);
		if (!p)
		{
			Con_Printf ("Not enough free particles\n");
			break;
		}

		p->die = 99999;
		p->color = (-c) & 15;
		p->type = pt_static;
		VectorCopy (vec3_origin, p->vel);
		VectorCopy (org, p->org);
	}

	fclose (f);
	Con_Printf ("%i points read\n", c);
}

/*
===============
R_ParseParticleEffect

Parse an effect out of the server message
===============
*/
void R_ParseParticleEffect (void)
{
	vec3_t org, dir;
	int    i, count, msgcount, color;

	for (i = 0; i < 3; i++)
		org[i] = MSG_ReadCoord (cl.protocolflags);
	for (i = 0; i < 3; i++)
		dir[i] = MSG_ReadChar () * (1.0 / 16);
	msgcount = MSG_ReadByte ();
	color = MSG_ReadByte ();

	if (msgcount == 255)
		count = 1024;
	else
		count = msgcount;

	R_RunParticleEffect (org, dir, color, count);
}

/*
===============
R_ParticleExplosion
===============
*/
void R_ParticleExplosion (vec3_t org)
{
	int         i, j;
	particle_t *p;

	RT_ExplosionGlowAdd (org);

	if (CVAR_TO_BOOL (new_particles))
	{
		R_GpuParticles_Explosion (org);
		return;
	}

	for (i = 0; i < 1024; i++)
	{
		p = R_NewClassicParticle (1024 - i);
		if (!p)
			return;

		p->die = cl.time + 5;
		p->color = ramp1[0];
		p->ramp = rand () & 3;
		if (i & 1)
		{
			p->type = pt_explode;
			for (j = 0; j < 3; j++)
			{
				p->org[j] = org[j] + ((rand () % 32) - 16);
				p->vel[j] = (rand () % 512) - 256;
			}
		}
		else
		{
			p->type = pt_explode2;
			for (j = 0; j < 3; j++)
			{
				p->org[j] = org[j] + ((rand () % 32) - 16);
				p->vel[j] = (rand () % 512) - 256;
			}
		}
	}
}

/*
===============
R_ParticleExplosion2
===============
*/
void R_ParticleExplosion2 (vec3_t org, int colorStart, int colorLength)
{
	int         i, j;
	particle_t *p;
	int         colorMod = 0;

	RT_ExplosionGlowAdd (org);

	if (CVAR_TO_BOOL (new_particles))
	{
		R_GpuParticles_ColorExplosion (org, colorStart, colorLength);
		return;
	}

	for (i = 0; i < 512; i++)
	{
		p = R_NewClassicParticle (512 - i);
		if (!p)
			return;

		p->die = cl.time + 0.3;
		p->color = colorStart + (colorMod % colorLength);
		colorMod++;

		p->type = pt_blob;
		for (j = 0; j < 3; j++)
		{
			p->org[j] = org[j] + ((rand () % 32) - 16);
			p->vel[j] = (rand () % 512) - 256;
		}
	}
}

/*
===============
R_BlobExplosion
===============
*/
void R_BlobExplosion (vec3_t org)
{
	int         i, j;
	particle_t *p;

	RT_ExplosionGlowAdd (org);

	if (CVAR_TO_BOOL (new_particles))
	{
		R_GpuParticles_TarExplosion (org);
		return;
	}

	for (i = 0; i < 1024; i++)
	{
		p = R_NewClassicParticle (1024 - i);
		if (!p)
			return;

		p->die = cl.time + 1 + (rand () & 8) * 0.05;

		if (i & 1)
		{
			p->type = pt_blob;
			p->color = 66 + rand () % 6;
			for (j = 0; j < 3; j++)
			{
				p->org[j] = org[j] + ((rand () % 32) - 16);
				p->vel[j] = (rand () % 512) - 256;
			}
		}
		else
		{
			p->type = pt_blob2;
			p->color = 150 + rand () % 6;
			for (j = 0; j < 3; j++)
			{
				p->org[j] = org[j] + ((rand () % 32) - 16);
				p->vel[j] = (rand () % 512) - 256;
			}
		}
	}
}

static void R_MaybeSplashSoftwareBlood (vec3_t org, qboolean is_self_blood, int blood_mode)
{
	vec3_t      delta, impact, normal;
	const float max_dist = 100.0f;
	float       dist;

	if (blood_mode > 0 || is_self_blood || RT_ScreenLiquids_IsAcidSuppressingBlood () || cls.signon != SIGNONS)
		return;

	VectorSubtract (org, r_refdef.vieworg, delta);
	dist = VectorLength (delta);
	if (dist < max_dist && CL_TraceLine (r_refdef.vieworg, org, impact, normal, NULL) >= 0.99f)
	{
		const float s = RT_ScreenLiquids_ProximityStrength (dist, max_dist, 0.0f, 1.0f);
		RT_SplashBloodDropsPaced (1, 0.65f + 0.25f * s, 0.35f);
	}
}

/*
===============
R_RunParticleEffect
===============
*/
void R_RunParticleEffect (vec3_t org, vec3_t dir, int color, int count)
{
	int         i, j;
	particle_t *p;

	if (count == 1024)
	{
		R_FluidFX_OnExplosion (org, 128.0f, 0);
		if (CVAR_TO_BOOL (new_particles))
		{
			RT_ExplosionGlowAdd (org);
			R_GpuParticles_Explosion (org);
			return;
		}
	}
	if (R_GpuParticles_IsBloodColor (color, count))
	{
		const qboolean is_self_blood = RT_IsPlayerSelfBloodOrigin (org);
		const int      blood_mode = R_GpuParticles_BloodMode ();
		R_MaybeSplashSoftwareBlood (org, is_self_blood, blood_mode);
		R_PinnedNails_TryMonsterImpact (org, dir, color, count);
		if (blood_mode > 0)
		{
			R_GpuParticles_SpawnBlood (org, dir, color, count, !is_self_blood);
			return;
		}
		if (color == 225 && R_GpuParticles_Enabled ())
		{
			R_GpuParticles_LightningImpact (org, NULL);
			return;
		}
	}

	if (RT_Effects_ObserveClassicParticle (org))
		return;

	for (i = 0; i < count; i++)
	{
		p = R_NewClassicParticle (count - i);
		if (!p)
			return;

		if (count == 1024)
		{ // rocket explosion
			p->die = cl.time + 5;
			p->color = ramp1[0];
			p->ramp = rand () & 3;
			if (i & 1)
			{
				p->type = pt_explode;
				for (j = 0; j < 3; j++)
				{
					p->org[j] = org[j] + ((rand () % 32) - 16);
					p->vel[j] = (rand () % 512) - 256;
				}
			}
			else
			{
				p->type = pt_explode2;
				for (j = 0; j < 3; j++)
				{
					p->org[j] = org[j] + ((rand () % 32) - 16);
					p->vel[j] = (rand () % 512) - 256;
				}
			}
		}
		else
		{
			p->die = cl.time + 0.1 * (rand () % 5);
			p->color = (color & ~7) + (rand () & 7);
			p->type = pt_slowgrav;
			for (j = 0; j < 3; j++)
			{
				p->org[j] = org[j] + ((rand () & 15) - 8);
				p->vel[j] = dir[j] * 15; // + (rand()%300)-150;
			}
		}
	}
}

/*
===============
R_LavaSplash
===============
*/
void R_LavaSplash (vec3_t org)
{
	int         i, j, k;
	particle_t *p;
	float       vel;
	vec3_t      dir;

	for (i = -16; i < 16; i++)
		for (j = -16; j < 16; j++)
			for (k = 0; k < 1; k++)
			{
				p = R_NewClassicParticle ((15 - i) * 32 + (16 - j));
				if (!p)
					return;

				p->die = cl.time + 2 + (rand () & 31) * 0.02;
				p->color = 224 + (rand () & 7);
				p->type = pt_slowgrav;

				dir[0] = j * 8 + (rand () & 7);
				dir[1] = i * 8 + (rand () & 7);
				dir[2] = 256;

				p->org[0] = org[0] + dir[0];
				p->org[1] = org[1] + dir[1];
				p->org[2] = org[2] + (rand () & 63);

				VectorNormalize (dir);
				vel = 50 + (rand () & 63);
				VectorScale (dir, vel, p->vel);
			}
}

/*
===============
R_TeleportSplash
===============
*/
void R_TeleportSplash (vec3_t org)
{
	int         i, j, k;
	particle_t *p;
	float       vel;
	vec3_t      dir;

	for (i = -16; i < 16; i += 4)
		for (j = -16; j < 16; j += 4)
			for (k = -24; k < 32; k += 4)
			{
				p = R_NewClassicParticle ((7 - (i + 16) / 4) * 112 + (7 - (j + 16) / 4) * 14 + (14 - (k + 24) / 4));
				if (!p)
					return;

				p->die = cl.time + 0.2 + (rand () & 7) * 0.02;
				p->color = 7 + (rand () & 7);
				p->type = pt_slowgrav;

				dir[0] = j * 8;
				dir[1] = i * 8;
				dir[2] = k * 8;

				p->org[0] = org[0] + i + (rand () & 3);
				p->org[1] = org[1] + j + (rand () & 3);
				p->org[2] = org[2] + k + (rand () & 3);

				VectorNormalize (dir);
				vel = 50 + (rand () & 63);
				VectorScale (dir, vel, p->vel);
			}
}

static void R_InitClassicTrailParticle (particle_t *p, vec3_t start, vec3_t vec, int type, float *len)
{
	static int tracercount;
	int        j;

	VectorCopy (vec3_origin, p->vel);
	p->die = cl.time + 2;

	switch (type)
	{
	case 0: // rocket trail
		p->ramp = (rand () & 3);
		p->color = ramp3[(int)p->ramp];
		p->type = pt_fire;
		for (j = 0; j < 3; j++)
			p->org[j] = start[j] + ((rand () % 6) - 3);
		break;

	case 1: // smoke smoke
		p->ramp = (rand () & 3) + 2;
		p->color = ramp3[(int)p->ramp];
		p->type = pt_fire;
		for (j = 0; j < 3; j++)
			p->org[j] = start[j] + ((rand () % 6) - 3);
		break;

	case 2: // blood
		p->type = pt_grav;
		p->color = 67 + (rand () & 3);
		for (j = 0; j < 3; j++)
			p->org[j] = start[j] + ((rand () % 6) - 3);
		break;

	case 3:
	case 5: // tracer
		p->die = cl.time + 0.5;
		p->type = pt_static;
		p->color = (type == 3 ? 52 : 230) + ((tracercount & 4) << 1);
		tracercount++;

		VectorCopy (start, p->org);
		if (tracercount & 1)
		{
			p->vel[0] = 30 * vec[1];
			p->vel[1] = 30 * -vec[0];
		}
		else
		{
			p->vel[0] = 30 * -vec[1];
			p->vel[1] = 30 * vec[0];
		}
		break;

	case 4: // slight blood
		p->type = pt_grav;
		p->color = 67 + (rand () & 3);
		for (j = 0; j < 3; j++)
			p->org[j] = start[j] + ((rand () % 6) - 3);
		*len -= 3;
		break;

	case 6: // voor trail
		p->color = 9 * 16 + 8 + (rand () & 3);
		p->type = pt_static;
		p->die = cl.time + 0.3;
		for (j = 0; j < 3; j++)
			p->org[j] = start[j] + ((rand () & 15) - 8);
		break;

	default:
		break;
	}
}

/*
===============
R_RocketTrail

FIXME -- rename function and use #defined types instead of numbers
===============
*/
void R_RocketTrail (vec3_t start, vec3_t end, int type)
{
	vec3_t      vec;
	float       len;
	particle_t *p;
	int         dec;

	VectorSubtract (end, start, vec);
	len = VectorNormalize (vec);
	if (type < 128)
		dec = 3;
	else
	{
		dec = 1;
		type -= 128;
	}

	if (R_GpuParticles_BloodMode () > 0 && (type == 2 || type == 4))
	{
		R_GpuParticles_SpawnGibTrail (start, end, type == 2);
		return;
	}

	const qboolean shaderSmoke = (type == 0 || type == 1) && CVAR_TO_BOOL (r_smoke);

	while (len > 0)
	{
		len -= dec;

		if (shaderSmoke)
		{
			VectorAdd (start, vec, start);
			continue;
		}

		p = R_NewClassicParticle (1);
		if (!p)
			return;

		R_InitClassicTrailParticle (p, start, vec, type, &len);
		VectorAdd (start, vec, start);
	}
}

/*
===============
CL_RunParticles -- johnfitz -- all the particle behavior, separated from R_DrawParticles
===============
*/
void CL_RunParticles (void)
{
	particle_t   *p, *kill;
	int           i;
	float         time1, time2, time3, dvel, frametime, grav;
	extern cvar_t sv_gravity;

	frametime = q_max (0.0, cl.time - cl.oldtime);
	time3 = frametime * 15;
	time2 = frametime * 10;
	time1 = frametime * 5;
	grav = frametime * sv_gravity.value * 0.05;
	dvel = 4 * frametime;

	for (;;)
	{
		kill = active_particles;
		if (kill && kill->die < cl.time)
		{
			active_particles = kill->next;
			kill->next = free_particles;
			free_particles = kill;
			continue;
		}
		break;
	}

	for (p = active_particles; p; p = p->next)
	{
		for (;;)
		{
			kill = p->next;
			if (kill && kill->die < cl.time)
			{
				p->next = kill->next;
				kill->next = free_particles;
				free_particles = kill;
				continue;
			}
			break;
		}

		p->org[0] += p->vel[0] * frametime;
		p->org[1] += p->vel[1] * frametime;
		p->org[2] += p->vel[2] * frametime;

		switch (p->type)
		{
		case pt_static:
			break;
		case pt_fire:
			p->ramp += time1;
			if (p->ramp >= 6)
				p->die = -1;
			else
				p->color = ramp3[(int)p->ramp];
			p->vel[2] += grav;
			break;

		case pt_explode:
			p->ramp += time2;
			if (p->ramp >= 8)
				p->die = -1;
			else
				p->color = ramp1[(int)p->ramp];
			for (i = 0; i < 3; i++)
				p->vel[i] += p->vel[i] * dvel;
			p->vel[2] -= grav;
			break;

		case pt_explode2:
			p->ramp += time3;
			if (p->ramp >= 8)
				p->die = -1;
			else
				p->color = ramp2[(int)p->ramp];
			for (i = 0; i < 3; i++)
				p->vel[i] -= p->vel[i] * frametime;
			p->vel[2] -= grav;
			break;

		case pt_blob:
			for (i = 0; i < 3; i++)
				p->vel[i] += p->vel[i] * dvel;
			p->vel[2] -= grav;
			break;

		case pt_blob2:
			for (i = 0; i < 2; i++)
				p->vel[i] -= p->vel[i] * dvel;
			p->vel[2] -= grav;
			break;

		case pt_grav:
		case pt_slowgrav:
			p->vel[2] -= grav;
			break;
		}
	}
}

/*
===============
R_DrawParticlesFaces
===============
*/
static void R_DrawParticlesFaces (cb_context_t *cbx)
{
	particle_t   *p;
	float         scale, texcoord_scale;
	vec3_t        up, right, up_right, p_up_right;
	float         texturescalefactor;
	extern cvar_t r_particles; // johnfitz

	if (CVAR_TO_INT32(r_particles) == 0)
	{
		rt_particles_classic = 0;
		return;
	}

	if (!active_particles)
	{
		rt_particles_classic = 0;
		return;
	}

	double prof_fill = RT_Prof_Begin ();

	const gltexture_t *texture = GetParticleTexture (&texturescalefactor);

	if (QUAD_PARTICLES)
	{
		VectorScale (vup, 0.75, up);
		VectorScale (vright, 0.75, right);
		texcoord_scale = 0.5f;
	}
	else
	{
		VectorScale (vup, 1.5, up);
		VectorScale (vright, 1.5, right);
		texcoord_scale = 1.0f;
	}

	for (int i = 0; i < 3; ++i)
		up_right[i] = up[i] + right[i];

	int num_particles = 0;
	for (p = active_particles; p; p = p->next)
		num_particles += 1;

	rt_particles_classic = num_particles;

	if (!QUAD_PARTICLES && CVAR_TO_BOOL (r_particles_points) && CVAR_TO_BOOL (r_particle_lighting))
	{
		const qboolean lit_particles = CVAR_TO_BOOL (r_particle_lighting);
		QrParticlePoint *points = RT_AllocScratchMemory (num_particles * sizeof (QrParticlePoint));
		int             current_point = 0;

		for (p = active_particles; p; p = p->next)
		{
			// hack a scale up to keep particles from disapearing
			scale = (p->org[0] - r_origin[0]) * vpn[0] + (p->org[1] - r_origin[1]) * vpn[1] + (p->org[2] - r_origin[2]) * vpn[2];
			if (scale < 20)
				scale = 1 + 0.08; // johnfitz -- added .08 to be consistent
			else
				scale = 1 + scale * 0.004;

			scale *= texturescalefactor; // johnfitz -- compensate for apparent size of different particle textures

			byte *c = (byte *)&d_8to24table[(int)p->color];
			float          glow    = 0.0f;
			const qboolean selflit = RT_ExplosionGlowAt (p->org, &glow);

			points[current_point].position[0] = p->org[0];
			points[current_point].position[1] = p->org[1];
			points[current_point].position[2] = p->org[2];
			points[current_point].packedColor =
				selflit ? RT_PackColorToUint32 ((byte)(c[0] * glow), (byte)(c[1] * glow), (byte)(c[2] * glow), 255)
				        : RT_PackColorToUint32 (c[0], c[1], c[2], 255);
			points[current_point].size = scale;
			points[current_point].cluster =
				selflit ? QR_PARTICLE_CLUSTER_SELF_LIT
				        : (lit_particles ? (uint32_t)RT_ParticleClusterAt (p->org) : 0u);
			current_point++;
		}

		// One add for the whole batch: nothing reads the counter while the particles are emitted.
		Atomic_AddUInt32 (&rs_particles, num_particles);
		RT_Prof_End (RT_PROF_PARTICLES_FILL, prof_fill);

		QrParticleUploadInfo info = {
			.pPoints = points,
			.count = num_particles,
			.material = texture ? texture->rtmaterial : QR_NO_MATERIAL,
			.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
			                 QR_RASTERIZED_GEOMETRY_STATE_PARTICLE | QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE,
			.smokeLook = {{ CVAR_TO_BOOL (r_particle_light_debug) ? 1.0f : 0.0f,
			                r_particle_light_direct.value,
			                r_particle_light_gain.value, r_particle_light_floor.value }},
			.viewRight = {{ vright[0], vright[1], vright[2] }},
			.viewUp = {{ vup[0], vup[1], vup[2] }},
		};

		rt_particle_upload_bytes += (uint64_t)num_particles * sizeof (QrParticlePoint);
		double prof_upload = RT_Prof_Begin ();
		QrResult r = qrUploadParticles (vulkan_globals.instance, &info);
		RT_Prof_End (RT_PROF_PARTICLES_UPLOAD, prof_upload);
		QR_CHECK (r);
		return;
	}

	QrVertex *vertices;
	if (QUAD_PARTICLES)
		vertices = RT_AllocScratchMemoryNulled (num_particles * 4 * sizeof (QrVertex));
	else
		vertices = RT_AllocScratchMemoryNulled (num_particles * 3 * sizeof (QrVertex));


	int current_vertex = 0;
	const qboolean lit_particles = CVAR_TO_BOOL (r_particle_lighting);
	for (p = active_particles; p; p = p->next)
	{
		// hack a scale up to keep particles from disapearing
		scale = (p->org[0] - r_origin[0]) * vpn[0] + (p->org[1] - r_origin[1]) * vpn[1] + (p->org[2] - r_origin[2]) * vpn[2];
		if (scale < 20)
			scale = 1 + 0.08; // johnfitz -- added .08 to be consistent
		else
			scale = 1 + scale * 0.004;

		scale *= texturescalefactor; // johnfitz -- compensate for apparent size of different particle textures

		byte *c = (byte *)&d_8to24table[(int)p->color];
		float          glow    = 0.0f;
		const qboolean selflit = RT_ExplosionGlowAt (p->org, &glow);
		// All vertices of one particle carry the same colour, so it is packed once per particle.
		const uint32_t packed_color =
			selflit ? RT_PackColorToUint32 ((byte)(c[0] * glow), (byte)(c[1] * glow), (byte)(c[2] * glow), 255)
			        : RT_PackColorToUint32 (c[0], c[1], c[2], 255);
		const uint32_t particle_cluster =
			selflit ? QR_PARTICLE_CLUSTER_SELF_LIT
			        : (lit_particles ? (uint32_t)RT_ParticleClusterAt (p->org) : 0u);

		vertices[current_vertex].position[0] = p->org[0];
		vertices[current_vertex].position[1] = p->org[1];
		vertices[current_vertex].position[2] = p->org[2];
		vertices[current_vertex].texCoord[0] = 0.0f;
		vertices[current_vertex].texCoord[1] = 0.0f;
		vertices[current_vertex].packedColor = packed_color;
		current_vertex++;

		vertices[current_vertex].position[0] = p->org[0] + scale * up[0];
		vertices[current_vertex].position[1] = p->org[1] + scale * up[1];
		vertices[current_vertex].position[2] = p->org[2] + scale * up[2];
		vertices[current_vertex].texCoord[0] = texcoord_scale;
		vertices[current_vertex].texCoord[1] = 0.0f;
		vertices[current_vertex].packedColor = packed_color;
		current_vertex++;

		if (QUAD_PARTICLES)
		{
			VectorMA (p->org, scale, up_right, p_up_right);
			vertices[current_vertex].position[0] = p_up_right[0];
			vertices[current_vertex].position[1] = p_up_right[1];
			vertices[current_vertex].position[2] = p_up_right[2];
			vertices[current_vertex].texCoord[0] = texcoord_scale;
			vertices[current_vertex].texCoord[1] = texcoord_scale;
			vertices[current_vertex].packedColor = packed_color;
			current_vertex++;
		}

		vertices[current_vertex].position[0] = p->org[0] + scale * right[0];
		vertices[current_vertex].position[1] = p->org[1] + scale * right[1];
		vertices[current_vertex].position[2] = p->org[2] + scale * right[2];
		vertices[current_vertex].texCoord[0] = 0.0f;
		vertices[current_vertex].texCoord[1] = texcoord_scale;
		vertices[current_vertex].packedColor = packed_color;
		current_vertex++;

		if (lit_particles || selflit)
		{
			for (int v = 0; v < (QUAD_PARTICLES ? 4 : 3); ++v)
				vertices[current_vertex - 1 - v].cluster = particle_cluster;
		}
	}

	// One add for the whole batch: nothing reads the counter while the particles are emitted.
	Atomic_AddUInt32 (&rs_particles, num_particles);
	RT_Prof_End (RT_PROF_PARTICLES_FILL, prof_fill);

	QrRasterizedGeometryUploadInfo info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = current_vertex,
		.pVertices = vertices,
		.indexCount = QUAD_PARTICLES ? num_particles * 6 : 0,
		.pIndices = QUAD_PARTICLES ? quadindices : NULL,
		.transform = RT_TRANSFORM_IDENTITY,
		.color = RT_COLOR_WHITE,
		.material = texture ? texture->rtmaterial : QR_NO_MATERIAL,
		// The sprite marker is unconditional: the traced stand-ins of the reflect/refract rays are
		// captured from it whatever shades the raster copy (the lit pipeline or the world one).
		.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
		                 QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE |
		                 (lit_particles ? QR_RASTERIZED_GEOMETRY_STATE_PARTICLE : 0),
		.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA,
		.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
		.smokeLook = {{ CVAR_TO_BOOL (r_particle_light_debug) ? 1.0f : 0.0f,
		                r_particle_light_direct.value,
		                r_particle_light_gain.value, r_particle_light_floor.value }},
	};

	rt_particle_upload_bytes += (uint64_t)current_vertex * sizeof (QrVertex) +
	                            (uint64_t)(QUAD_PARTICLES ? num_particles * 6 : 0) * sizeof (uint32_t);
	double prof_upload = RT_Prof_Begin ();
    QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
	RT_Prof_End (RT_PROF_PARTICLES_UPLOAD, prof_upload);
	QR_CHECK (r);
}

/*
===============
R_DrawParticles -- johnfitz -- moved all non-drawing code to CL_RunParticles
===============
*/
void R_DrawParticles (cb_context_t *cbx)
{
	R_BeginDebugUtilsLabel (cbx, "Particles");

	R_GpuParticles_UploadDecals ();
	R_DrawParticlesFaces (cbx);
	R_EndDebugUtilsLabel (cbx);
}

/*
===============
R_DrawParticles_ShowTris -- johnfitz
===============
*/
void R_DrawParticles_ShowTris (cb_context_t *cbx)
{
}
