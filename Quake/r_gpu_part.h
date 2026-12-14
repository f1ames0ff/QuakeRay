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

#ifndef R_GPU_PART_H
#define R_GPU_PART_H

#include <qray/qray.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline int R_GpuParticles_IsBloodColor (int color, int count)
{
	if (count == 1024)
		return 0;
	return ((color >= 64 && color <= 79) || color == 225) ? 1 : 0;
}

int  R_GpuParticles_Enabled (void);
int  R_GpuParticles_BloodMode (void);
void       R_GpuParticles_InitImpactDecals (void);
QrMaterial R_GpuParticles_GetBloodNailDecalMaterial (void);
void       R_GpuParticles_UploadDecals (void);
void R_GpuParticles_UploadMapMedia (void);
void R_GpuParticles_Clear (void);
void R_GpuParticles_SpawnBlood (const float org[3], const float dir[3], int color, int count, int allow_screen_blood);
void R_GpuParticles_SpawnBloodStream (const float org[3], const float wallNormal[3], int count);
int  R_GpuParticles_ProbeWallNormal (const float org[3], float outNormal[3]);
void R_GpuParticles_SpawnGibTrail (const float start[3], const float end[3], int heavy);
void R_ParticleGunshot (const float org[3], int count);
void R_GpuParticles_TrackSpikeEntity (int entnum, const float curOrg[3], const float prevServerOrg[3],
                                      const float angles[3], int superSpike);
int  R_GpuParticles_ConsumeTrackedSpike (const float org[3], int preferredSuper, float maxPerpDist,
                                         float outDir[3], int *outSuperSpike);
void R_GpuParticles_EjectPinnedNail (const float worldPos[3], const float centerPos[3], int superSpike);
void R_GpuParticles_SpikeImpact (const float org[3], int superSpike);
void R_GpuParticles_LightningImpact (const float org[3], const float surfNormalHint[3]);
void R_GpuParticles_Explosion (const float org[3]);
void R_GpuParticles_TarExplosion (const float org[3]);
void R_GpuParticles_ColorExplosion (const float org[3], int colorStart, int colorLength);
void R_GpuParticles_WaterSplash (const float org[3], const float vel[3], int contents);

#ifdef __cplusplus
}
#endif

#endif /* R_GPU_PART_H */
