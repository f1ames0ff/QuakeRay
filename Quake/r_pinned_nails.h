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

#ifndef R_PINNED_NAILS_H
#define R_PINNED_NAILS_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
	const float *org;
	const float *inDirHint;
	const float *fallbackPos;
	const float *fallbackNormal;
	int          fallbackHit;
	int          superSpike;
} pinned_wall_impact_t;

void R_PinnedNails_Clear (void);
void R_PinnedNails_OnModelsReloaded (void);
void R_PinnedNails_UpdateClient (void);
int  R_PinnedNails_TryStickWall (const pinned_wall_impact_t *impact);
void R_PinnedNails_SuppressNextMonsterImpact (const float org[3], int superSpike);
void R_PinnedNails_PinDirectRagdollImpact (int entnum, const float hitPos[3], const float inDir[3], int superSpike);
void R_PinnedNails_AddPermanentWallPin (int entnum, const float wallPos[3], const float anchorPos[3],
                                        const float wallNormal[3], const float inDir[3], float partRadiusQu);
void R_PinnedNails_TryMonsterImpact (const float org[3], const float dir[3], int color, int count);
void R_PinnedNails_Upload (void);

#ifdef __cplusplus
}
#endif

#endif /* R_PINNED_NAILS_H */
