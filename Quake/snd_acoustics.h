/*
 * snd_acoustics.h -- Client BSP geometry adapter for OpenAL EFX acoustics
 *
 * Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#ifndef __SND_ACOUSTICS__
#define __SND_ACOUSTICS__

#include "q_sound.h"

#include <qray/audio_acoustics.h>
#include <qray/audio_efx.h>

#define SNDAC_PROBE_RAYS QR_AUDIO_PROBE_RAYS

typedef QrAudioSourceClass sndac_sound_class_t;

#define SNDAC_CLASS_DEFAULT      QR_AUDIO_CLASS_DEFAULT
#define SNDAC_CLASS_HEAVY_WEAPON QR_AUDIO_CLASS_HEAVY_WEAPON
#define SNDAC_CLASS_EXPLOSION    QR_AUDIO_CLASS_EXPLOSION

void SNDAC_Reset (void);
void SNDAC_UpdateRoom (QrAudioRoomProbe *out_probe, float dt);
void SNDAC_EvalSource (int channel_index, const channel_t *ch, float dt, qboolean force_eval, QrAudioSourceAcoustic *out_ac);
void SNDAC_ReleaseChannel (int channel_index);

static inline int SNDAC_AsciiLower (int c)
{
	return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
}

static inline int SNDAC_ContainsCI (const char *haystack, const char *needle)
{
	const char *h;

	if (!haystack || !needle || !needle[0])
		return 0;
	for (h = haystack; *h; h++)
	{
		const char *a = h;
		const char *b = needle;

		while (*a && *b && SNDAC_AsciiLower ((unsigned char)*a) == SNDAC_AsciiLower ((unsigned char)*b))
		{
			a++;
			b++;
		}
		if (!*b)
			return 1;
	}
	return 0;
}

static inline int SNDAC_MatchesAny (const char *haystack, const char *const *tokens, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		if (SNDAC_ContainsCI (haystack, tokens[i]))
			return 1;
	}
	return 0;
}

static inline sndac_sound_class_t SNDAC_ClassifySound (const char *sfx_name)
{
	static const char *const kExplosionTokens[] = {
		"r_exp", "expl", "sboom", "boom", "thunder", "deton", "blast"
	};
	static const char *const kHeavyWeaponTokens[] = {
		"weapons/sgun1", "weapons/grenade", "weapons/shotgn2", "weapons/guncock",
		"weapons/lstart", "weapons/lhit", "soldier/sattck1", "enforcer/enfire",
		"shambler/sattck1"
	};

	if (!sfx_name || !sfx_name[0] || SNDAC_ContainsCI (sfx_name, "nav_editor/"))
		return SNDAC_CLASS_DEFAULT;
	if (SNDAC_MatchesAny (sfx_name, kExplosionTokens, (int)(sizeof (kExplosionTokens) / sizeof (kExplosionTokens[0]))))
		return SNDAC_CLASS_EXPLOSION;
	if (SNDAC_MatchesAny (sfx_name, kHeavyWeaponTokens, (int)(sizeof (kHeavyWeaponTokens) / sizeof (kHeavyWeaponTokens[0]))))
		return SNDAC_CLASS_HEAVY_WEAPON;
	return SNDAC_CLASS_DEFAULT;
}

#define SNDAC_EXPLOSION_MIX_SCALE          0.75f
#define SNDAC_WEAPON_AMMO_PICKUP_MIX_SCALE 0.75f

static inline int SNDAC_IsWeaponAmmoPickup (const char *sfx_name)
{
	static const char *const kWeaponAmmoPickupTokens[] = {
		"weapons/pkup", "weapons/lock4", "items/ammo", "items/pack",
		"items/backpack", "ammo_pickup", "weapon_pickup", "weap_pickup"
	};

	if (!sfx_name || !sfx_name[0] || SNDAC_ContainsCI (sfx_name, "nav_editor/"))
		return 0;
	return SNDAC_MatchesAny (sfx_name, kWeaponAmmoPickupTokens,
	                         (int)(sizeof (kWeaponAmmoPickupTokens) / sizeof (kWeaponAmmoPickupTokens[0])));
}

static inline float SNDAC_MixGainScale (const char *sfx_name)
{
	if (!sfx_name || !sfx_name[0])
		return 1.0f;
	if (SNDAC_ClassifySound (sfx_name) == SNDAC_CLASS_EXPLOSION)
		return SNDAC_EXPLOSION_MIX_SCALE;
	if (SNDAC_IsWeaponAmmoPickup (sfx_name))
		return SNDAC_WEAPON_AMMO_PICKUP_MIX_SCALE;
	return 1.0f;
}

static inline float SNDAC_AttenuationScale (sndac_sound_class_t sound_class)
{
	return qrAudioClassAttenuationScale (sound_class);
}

static inline float SNDAC_GainBoost (sndac_sound_class_t sound_class)
{
	return qrAudioClassGainBoost (sound_class);
}

static inline float SNDAC_DistanceAttenuation (float dist_norm)
{
	return qrAudioDistanceAttenuation (dist_norm);
}

static inline float SNDAC_ReverbWeight (sndac_sound_class_t sound_class)
{
	return qrAudioClassReverbWeight (sound_class);
}

static inline void SNDAC_CombineRoomHits (const float *ray_dist_m, const int *ray_is_sky, int ray_count,
                                          QrAudioRoomProbe *out_probe)
{
	qrAudioCombineRoomHits (ray_dist_m, ray_is_sky, ray_count, out_probe);
}

#endif /* __SND_ACOUSTICS__ */
