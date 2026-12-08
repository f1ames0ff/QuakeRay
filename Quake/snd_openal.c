/*
 * snd_openal.c -- OpenAL Soft output backend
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

#include "quakedef.h"
#include "snd_openal.h"
#include "snd_eq.h"
#include "snd_acoustics.h"

#include <qray/audio_device.h>
#include <qray/audio_efx.h>

extern cvar_t s_openal_max_sources;
extern cvar_t s_openal_hrtf_profile;
extern cvar_t s_efx;
extern cvar_t s_efx_reverb_gain;
extern cvar_t s_efx_occlusion;
extern cvar_t s_efx_underwater;

snd_output_t snd_output;

#define SNDAL_MAX_BUFFERS   1024
#define SNDAL_MUSIC_BUFFERS 8
#define SNDAL_MUSIC_SAMPLES 1024

typedef struct
{
	ALuint      buffer;
	ALuint      direct_buffer;
	sfx_t      *sfx;
	sfxcache_t *cache;
} sndal_buffer_t;

typedef struct
{
	ALuint     source;
	channel_t *channel;
	int        index;
	qboolean   started;
	qboolean   looping;
	qboolean   direct;
} sndal_source_t;

static ALCdevice         *sndal_device;
static ALCcontext        *sndal_context;
static qboolean           sndal_context_current;
static qboolean           sndal_active;
static qboolean           sndal_blocked;
static qboolean           sndal_has_direct_channels;
static qboolean           sndal_has_direct_channels_remix;
static qboolean           sndal_has_resampler;
static qboolean           sndal_has_pause_device;
static int                sndal_hrtf_status = -1;
static int                sndal_resampler = -1;
static char               sndal_hrtf_name[128];
static char               sndal_resampler_name[64];
static int                sndal_rawpos;
static double             sndal_clockfrac;
static double             sndal_lasttime;
static float              sndal_frame_dt;
static QrAudioEfx         sndal_efx;

static sndal_source_t     sndal_sources[MAX_CHANNELS];
static int                sndal_numsources;
static int                sndal_binding[MAX_CHANNELS];

static sndal_buffer_t     sndal_buffers[SNDAL_MAX_BUFFERS];
static int                sndal_numbuffers;

static ALuint             sndal_music_source;
static ALuint             sndal_music_buffers[SNDAL_MUSIC_BUFFERS];
static ALuint             sndal_music_free[SNDAL_MUSIC_BUFFERS];
static int                sndal_music_numfree;
static int                sndal_music_queued;
static qboolean           sndal_music_paused;
static short              sndal_music_pcm[SNDAL_MUSIC_SAMPLES * 2];
static sndeq_state_t      sndal_music_eq;

static LPALCDEVICEPAUSESOFT  sndal_pause_device;
static LPALCDEVICERESUMESOFT sndal_resume_device;

static int SNDAL_AllocSource (void);
static void SNDAL_ReleaseSlot (int slot);
static ALuint SNDAL_GetBuffer (channel_t *ch, qboolean direct);
static void SNDAL_DeleteBuffers (void);
static void SNDAL_FlushMusic (void);
static void SNDAL_MusicShutdown (void);

static qboolean SNDAL_ChannelIsDirect (channel_t *ch)
{
	int index = (int)(ch - snd_channels);

	return (index < NUM_AMBIENTS || ch->entnum == cl.viewentity) ? true : false;
}

static qboolean SNDAL_IsLooping (sfxcache_t *sc)
{
	return (sc->loopstart >= 0 && sc->loopstart < sc->length) ? true : false;
}

static float SNDAL_ChannelDistance (channel_t *ch)
{
	vec3_t direction;

	if (SNDAL_ChannelIsDirect (ch))
		return 0.0f;
	VectorSubtract (ch->origin, listener_origin, direction);
	return VectorLength (direction) * ch->dist_mult;
}

static void SNDAL_GetEfxConfig (QrAudioEfxConfig *cfg)
{
	cfg->mode = (int)s_efx.value;
	cfg->reverb_gain = s_efx_reverb_gain.value;
	cfg->enable_occlusion = (s_efx_occlusion.value != 0.0f) ? 1 : 0;
	cfg->enable_underwater = (s_efx_underwater.value != 0.0f) ? 1 : 0;
}

static float SNDAL_Clampf (float x, float lo, float hi)
{
	if (!isfinite (x) || x < lo)
		return lo;
	if (x > hi)
		return hi;
	return x;
}

static float SNDAL_ChannelDryAtten (channel_t *ch)
{
	if (SNDAL_ChannelIsDirect (ch))
		return 1.0f;
	return SNDAC_DistanceAttenuation (SNDAL_ChannelDistance (ch));
}

static qboolean SNDAL_ChannelAudible (channel_t *ch)
{
	return (SNDAL_ChannelDryAtten (ch) > 0.0f) ? true : false;
}

static float SNDAL_ChannelBaseGain (channel_t *ch)
{
	float gain = (ch->master_vol / 510.0f) * sfxvolume.value;

	if (!SNDAL_ChannelIsDirect (ch))
	{
		const char *name = ch->sfx ? ch->sfx->name : NULL;

		gain *= SNDAC_GainBoost (SNDAC_ClassifySound (name));
	}
	return SNDAL_Clampf (gain, 0.0f, 4.0f);
}

static void SNDAL_UpdateSourceState (channel_t *ch, int slot, float dt, qboolean force_eval)
{
	ALuint   source = sndal_sources[slot].source;
	qboolean relative = SNDAL_ChannelIsDirect (ch);
	float    base_gain = SNDAL_ChannelBaseGain (ch);
	float    dry_atten = SNDAL_ChannelDryAtten (ch);

	alSourcei (source, AL_SOURCE_RELATIVE, relative ? AL_TRUE : AL_FALSE);
	if (relative)
		alSource3f (source, AL_POSITION, 0.0f, 0.0f, 0.0f);
	else
		alSource3f (source, AL_POSITION, ch->origin[0], ch->origin[1], ch->origin[2]);

	if (sndal_efx.available)
	{
		QrAudioSourceAcoustic ac = {0};
		QrAudioEfxConfig      cfg;
		float                 source_gain;

		SNDAC_EvalSource (sndal_sources[slot].index, ch, dt, force_eval, &ac);
		ac.dry_atten = dry_atten;
		SNDAL_GetEfxConfig (&cfg);
		source_gain = qrAudioEfxComputeSourceGain (&sndal_efx, &ac, &cfg, base_gain, &ac.dry_scale, &ac.wet_scale);
		alSourcef (source, AL_GAIN, source_gain);
		qrAudioEfxApplySource (&sndal_efx, slot, source, &ac, &cfg);
	}
	else
	{
		alSourcef (source, AL_GAIN, SNDAL_Clampf (base_gain * dry_atten, 0.0f, 1.0f));
	}
}

static int SNDAL_AllocSource (void)
{
	int i;
	int candidate = -1;

	for (i = 0; i < sndal_numsources; i++)
	{
		if (!sndal_sources[i].channel)
			return i;
		if (sndal_sources[i].index >= MAX_DYNAMIC_CHANNELS + NUM_AMBIENTS && !SNDAL_ChannelAudible (sndal_sources[i].channel))
			candidate = i;
	}
	if (candidate >= 0)
	{
		SNDAL_ReleaseSlot (candidate);
		return candidate;
	}
	return -1;
}

static void SNDAL_ReleaseSlot (int slot)
{
	if (slot < 0 || slot >= sndal_numsources)
		return;
	if (!sndal_sources[slot].channel)
		return;

	alSourceStop (sndal_sources[slot].source);
	qrAudioEfxDetachSource (&sndal_efx, sndal_sources[slot].source);
	alSourcei (sndal_sources[slot].source, AL_BUFFER, 0);
	alSourcei (sndal_sources[slot].source, AL_LOOPING, AL_FALSE);
	if (sndal_has_direct_channels)
		alSourcei (sndal_sources[slot].source, AL_DIRECT_CHANNELS_SOFT, AL_FALSE);
	SNDAC_ReleaseChannel (sndal_sources[slot].index);
	sndal_binding[sndal_sources[slot].index] = -1;
	sndal_sources[slot].channel = NULL;
	sndal_sources[slot].index = -1;
	sndal_sources[slot].started = false;
	sndal_sources[slot].looping = false;
	sndal_sources[slot].direct = false;
}

static short *SNDAL_PrepareMonoPcm (const sfxcache_t *sc, qboolean eq)
{
	short *mono = (short *)Mem_Alloc ((size_t)sc->length * sizeof (short));
	int    i;

	if (!mono)
		return NULL;
	if (sc->width == 1)
	{
		const signed char *src = (const signed char *)sc->data;
		for (i = 0; i < sc->length; i++)
			mono[i] = (short)(src[i] * 256);
	}
	else
	{
		const short *src = (const short *)sc->data;
		for (i = 0; i < sc->length; i++)
			mono[i] = src[i];
	}
	if (eq)
		SNDEQ_FilterBuffer (mono, sc->length, sc->speed);
	return mono;
}

static qboolean SNDAL_UploadDirectStereo (ALuint buffer, const sfxcache_t *sc, const short *mono)
{
	short *stereo = (short *)Mem_Alloc ((size_t)sc->length * 2u * sizeof (short));
	int    i;

	if (!stereo)
		return false;
	for (i = 0; i < sc->length; i++)
	{
		short s = mono[i];
		stereo[i * 2] = s;
		stereo[i * 2 + 1] = s;
	}
	alBufferData (buffer, AL_FORMAT_STEREO16, stereo, (ALsizei)(sc->length * 4), sc->speed);
	Mem_Free (stereo);
	return true;
}

static ALuint SNDAL_CreateBuffer (sfxcache_t *sc, qboolean direct, qboolean eq)
{
	ALuint buffer = 0;
	short *mono = NULL;

	if (!sc || sc->length <= 0 || sc->speed <= 0)
		return 0;

	alGetError ();
	alGenBuffers (1, &buffer);
	if (!buffer)
		return 0;

	if (sc->width == 1 || eq || direct)
	{
		mono = SNDAL_PrepareMonoPcm (sc, eq);
		if (!mono)
		{
			alDeleteBuffers (1, &buffer);
			return 0;
		}
	}

	if (direct)
	{
		if (!SNDAL_UploadDirectStereo (buffer, sc, mono))
		{
			Mem_Free (mono);
			alDeleteBuffers (1, &buffer);
			return 0;
		}
	}
	else
	{
		const void *src = mono ? (const void *)mono : (const void *)sc->data;
		alBufferData (buffer, AL_FORMAT_MONO16, src, (ALsizei)(sc->length * 2), sc->speed);
	}

	if (mono)
		Mem_Free (mono);

	if (SNDAL_IsLooping (sc))
	{
		ALint points[2] = {sc->loopstart, sc->length};
		alBufferiv (buffer, AL_LOOP_POINTS_SOFT, points);
	}

	if (alGetError () != AL_NO_ERROR)
	{
		alDeleteBuffers (1, &buffer);
		return 0;
	}
	return buffer;
}

static ALuint SNDAL_GetBuffer (channel_t *ch, qboolean direct)
{
	sfx_t         *sfx = ch->sfx;
	sfxcache_t    *sc = sfx ? sfx->cache : NULL;
	sndal_buffer_t zero = {0};
	ALuint         buffer;
	int            i;
	qboolean       eq;

	if (!sc)
		return 0;

	eq = SNDEQ_Active ();

	for (i = 0; i < sndal_numbuffers; i++)
	{
		if (sndal_buffers[i].sfx == sfx && sndal_buffers[i].cache == sc)
		{
			if (direct)
			{
				if (!sndal_buffers[i].direct_buffer)
					sndal_buffers[i].direct_buffer = SNDAL_CreateBuffer (sc, true, eq);
				return sndal_buffers[i].direct_buffer;
			}
			if (!sndal_buffers[i].buffer)
				sndal_buffers[i].buffer = SNDAL_CreateBuffer (sc, false, eq);
			return sndal_buffers[i].buffer;
		}
	}
	if (sndal_numbuffers >= SNDAL_MAX_BUFFERS)
		return 0;

	buffer = SNDAL_CreateBuffer (sc, direct, eq);
	if (!buffer)
		return 0;

	sndal_buffers[sndal_numbuffers] = zero;
	if (direct)
		sndal_buffers[sndal_numbuffers].direct_buffer = buffer;
	else
		sndal_buffers[sndal_numbuffers].buffer = buffer;
	sndal_buffers[sndal_numbuffers].sfx = sfx;
	sndal_buffers[sndal_numbuffers].cache = sc;
	sndal_numbuffers++;
	return buffer;
}

static void SNDAL_DeleteBuffers (void)
{
	int i;

	for (i = 0; i < sndal_numbuffers; i++)
	{
		if (sndal_buffers[i].buffer)
		{
			alDeleteBuffers (1, &sndal_buffers[i].buffer);
			sndal_buffers[i].buffer = 0;
		}
		if (sndal_buffers[i].direct_buffer)
		{
			alDeleteBuffers (1, &sndal_buffers[i].direct_buffer);
			sndal_buffers[i].direct_buffer = 0;
		}
	}
	sndal_numbuffers = 0;
}

static qboolean SNDAL_ClampNonLoopingPos (channel_t *ch, const sfxcache_t *sc)
{
	int remaining_ticks = ch->end - paintedtime;
	int remaining_samples = S_OutputTicksToSamples (remaining_ticks, sc->speed);
	int start_pos;

	if (remaining_ticks <= 0 || remaining_samples <= 0)
		return false;
	start_pos = sc->length - remaining_samples;
	if (start_pos < 0)
		start_pos = 0;
	ch->pos = q_max (ch->pos, start_pos);
	return (ch->pos < sc->length) ? true : false;
}

static void SNDAL_ConfigureSource (channel_t *ch, int slot)
{
	ALuint      source;
	sfxcache_t *sc = ch->sfx->cache;
	ALuint      buffer;
	qboolean    direct;

	direct = (SNDAL_ChannelIsDirect (ch) && sndal_has_direct_channels) ? true : false;
	buffer = SNDAL_GetBuffer (ch, direct);
	if (!buffer)
	{
		SNDAL_ReleaseSlot (slot);
		return;
	}

	source = sndal_sources[slot].source;
	if (!SNDAL_IsLooping (sc) && !SNDAL_ClampNonLoopingPos (ch, sc))
	{
		ch->sfx = NULL;
		SNDAL_ReleaseSlot (slot);
		return;
	}
	alSourceStop (source);
	alSourcei (source, AL_BUFFER, 0);
	if (sndal_has_direct_channels)
		alSourcei (source, AL_DIRECT_CHANNELS_SOFT, direct ? (sndal_has_direct_channels_remix ? AL_REMIX_UNMATCHED_SOFT : AL_TRUE) : AL_FALSE);
	alSourcei (source, AL_BUFFER, (ALint)buffer);
	alSourcei (source, AL_LOOPING, SNDAL_IsLooping (sc) ? AL_TRUE : AL_FALSE);
	alSourcei (source, AL_SAMPLE_OFFSET, ch->pos);
	SNDAL_UpdateSourceState (ch, slot, 0.0f, true);

	sndal_sources[slot].started = false;
	sndal_sources[slot].looping = SNDAL_IsLooping (sc);
	sndal_sources[slot].direct = direct;
	if (!sndal_blocked)
	{
		alSourcePlay (source);
		sndal_sources[slot].started = true;
	}
}

void SNDAL_StartChannel (channel_t *ch)
{
	int index, slot;

	if (!sndal_active || !ch || !ch->sfx || !ch->sfx->cache)
		return;

	index = (int)(ch - snd_channels);
	if (index < 0 || index >= MAX_CHANNELS)
		return;

	slot = sndal_binding[index];
	if (slot < 0)
	{
		slot = SNDAL_AllocSource ();
		if (slot < 0)
			return;
		sndal_sources[slot].channel = ch;
		sndal_sources[slot].index = index;
		sndal_binding[index] = slot;
	}
	SNDAL_ConfigureSource (ch, slot);
}

void SNDAL_StopChannel (channel_t *ch)
{
	int index;

	if (!sndal_active || !ch)
		return;
	index = (int)(ch - snd_channels);
	if (index < 0 || index >= MAX_CHANNELS)
		return;
	if (sndal_binding[index] >= 0)
		SNDAL_ReleaseSlot (sndal_binding[index]);
}

void SNDAL_StopAll (void)
{
	int i;

	if (!sndal_active)
		return;
	for (i = 0; i < sndal_numsources; i++)
	{
		if (sndal_sources[i].channel)
			SNDAL_ReleaseSlot (i);
	}
}

void SNDAL_ClearBuffer (void)
{
	if (!sndal_active)
		return;
	SNDAL_StopAll ();
	SNDAL_FlushMusic ();
}

void SNDAL_ClearAll (void)
{
	sndeq_state_t zero_eq = {0};

	if (!sndal_active)
		return;
	SNDAL_StopAll ();
	qrAudioEfxReset (&sndal_efx);
	SNDAC_Reset ();
	SNDAL_DeleteBuffers ();
	sndal_music_eq = zero_eq;
}

static qboolean SNDAL_SyncNonLoopingSource (int slot, channel_t *ch, const sfxcache_t *sc, ALint state)
{
	ALint remaining_ticks = ch->end - paintedtime;
	int   remaining_samples = S_OutputTicksToSamples (remaining_ticks, sc->speed);

	if (sndal_sources[slot].started && state == AL_STOPPED)
		return false;
	if (state != AL_PLAYING && (remaining_ticks <= 0 || remaining_samples <= 0))
		return false;
	if (state != AL_PLAYING && sc->length - ch->pos > remaining_samples)
	{
		ch->pos = sc->length - remaining_samples;
		if (ch->pos < 0)
			ch->pos = 0;
		if (ch->pos >= sc->length)
			return false;
		alSourcei (sndal_sources[slot].source, AL_SAMPLE_OFFSET, ch->pos);
	}
	return true;
}

static void SNDAL_SyncSource (int slot)
{
	channel_t  *ch = sndal_sources[slot].channel;
	ALuint      source = sndal_sources[slot].source;
	sfxcache_t *sc;
	ALint       state = 0;
	ALint       offset = 0;
	qboolean    audible;

	if (!ch)
		return;
	if (!ch->sfx || (!ch->sfx->cache && !S_LoadSound (ch->sfx)))
	{
		SNDAL_ReleaseSlot (slot);
		return;
	}
	sc = ch->sfx->cache;
	if ((SNDAL_ChannelIsDirect (ch) && sndal_has_direct_channels) != sndal_sources[slot].direct)
	{
		SNDAL_ConfigureSource (ch, slot);
		return;
	}
	audible = SNDAL_ChannelAudible (ch);
	alGetSourcei (source, AL_SOURCE_STATE, &state);
	if (!sndal_sources[slot].looping && !SNDAL_SyncNonLoopingSource (slot, ch, sc, state))
	{
		ch->sfx = NULL;
		SNDAL_ReleaseSlot (slot);
		return;
	}

	SNDAL_UpdateSourceState (ch, slot, sndal_frame_dt, false);

	if (!audible)
	{
		if (state == AL_PLAYING)
			alSourcePause (source);
		return;
	}
	if (!sndal_blocked && state != AL_PLAYING)
	{
		alSourcePlay (source);
		sndal_sources[slot].started = true;
	}
	if (sndal_sources[slot].started)
	{
		alGetSourcei (source, AL_SAMPLE_OFFSET, &offset);
		if (offset >= 0 && offset <= sc->length)
			ch->pos = (int)offset;
	}
	if (sndal_sources[slot].looping)
		ch->end = paintedtime + S_SamplesToOutputTicks (sc->length - ch->pos, sc->speed);
}

static void SNDAL_UpdateListener (void)
{
	ALfloat orientation[6];
	ALfloat length;

	alListenerfv (AL_POSITION, listener_origin);

	length = listener_forward[0] * listener_forward[0] + listener_forward[1] * listener_forward[1] + listener_forward[2] * listener_forward[2];
	length += listener_up[0] * listener_up[0] + listener_up[1] * listener_up[1] + listener_up[2] * listener_up[2];
	if (length > 0.0001f)
	{
		orientation[0] = listener_forward[0];
		orientation[1] = listener_forward[1];
		orientation[2] = listener_forward[2];
		orientation[3] = listener_up[0];
		orientation[4] = listener_up[1];
		orientation[5] = listener_up[2];
		alListenerfv (AL_ORIENTATION, orientation);
	}
}

static void SNDAL_UpdateMusic (void)
{
	ALint  processed = 0;
	ALint  state = 0;
	ALuint buffer;
	int    available, i, n, sample, left, right;

	if (!sndal_music_source)
		return;

	alGetSourcei (sndal_music_source, AL_BUFFERS_PROCESSED, &processed);
	while (processed-- > 0)
	{
		buffer = 0;
		alSourceUnqueueBuffers (sndal_music_source, 1, &buffer);
		if (!buffer)
			break;
		if (sndal_music_numfree < SNDAL_MUSIC_BUFFERS)
			sndal_music_free[sndal_music_numfree++] = buffer;
		sndal_music_queued--;
	}
	if (sndal_music_queued < 0)
		sndal_music_queued = 0;

	available = s_rawend - sndal_rawpos;
	while (sndal_music_numfree > 0 && available > 0)
	{
		n = (available > SNDAL_MUSIC_SAMPLES) ? SNDAL_MUSIC_SAMPLES : available;
		for (i = 0; i < n; i++)
		{
			sample = (sndal_rawpos + i) & (MAX_RAW_SAMPLES - 1);
			left = s_rawsamples[sample].left / 512;
			right = s_rawsamples[sample].right / 512;
			if (left < -32768)
				left = -32768;
			else if (left > 32767)
				left = 32767;
			if (right < -32768)
				right = -32768;
			else if (right > 32767)
				right = 32767;
			sndal_music_pcm[i * 2] = (short)left;
			sndal_music_pcm[i * 2 + 1] = (short)right;
		}

		SNDEQ_Process (&sndal_music_eq, sndal_music_pcm, n, 2, snd_output.speed);

		buffer = sndal_music_free[--sndal_music_numfree];
		alGetError ();
		alBufferData (buffer, AL_FORMAT_STEREO16, sndal_music_pcm, (ALsizei)(n * 4), snd_output.speed);
		if (alGetError () != AL_NO_ERROR)
		{
			sndal_music_free[sndal_music_numfree++] = buffer;
			break;
		}
		alSourceQueueBuffers (sndal_music_source, 1, &buffer);
		if (alGetError () != AL_NO_ERROR)
		{
			sndal_music_free[sndal_music_numfree++] = buffer;
			break;
		}
		sndal_music_queued++;
		sndal_rawpos += n;
		available -= n;
	}

	if (sndal_rawpos > 0x40000000)
	{
		sndal_rawpos -= 0x40000000;
		s_rawend -= 0x40000000;
	}

	if (sndal_music_queued > 0 && !sndal_blocked && !sndal_music_paused)
	{
		alGetSourcei (sndal_music_source, AL_SOURCE_STATE, &state);
		if (state != AL_PLAYING)
			alSourcePlay (sndal_music_source);
	}
}

static void SNDAL_FlushMusic (void)
{
	sndeq_state_t zero_eq = {0};
	int           i;

	if (!sndal_music_source)
		return;

	alSourceStop (sndal_music_source);
	alSourcei (sndal_music_source, AL_BUFFER, 0);
	for (i = 0; i < SNDAL_MUSIC_BUFFERS; i++)
		sndal_music_free[i] = sndal_music_buffers[i];
	sndal_music_numfree = SNDAL_MUSIC_BUFFERS;
	sndal_music_queued = 0;
	sndal_rawpos = 0;
	sndal_music_eq = zero_eq;
}

void SNDAL_ClearMusic (void)
{
	if (!sndal_active)
		return;
	SNDAL_FlushMusic ();
	sndal_music_paused = false;
}

void SNDAL_PauseMusic (qboolean paused)
{
	sndal_music_paused = paused;
	if (sndal_active && sndal_music_source && paused)
		alSourcePause (sndal_music_source);
}

static float SNDAL_AdvanceClock (void)
{
	double now, delta;
	int    elapsed;

	if (!snd_output.ready || snd_output.speed <= 0)
		return 0.0f;

	now = Sys_DoubleTime ();
	if (sndal_blocked)
	{
		sndal_lasttime = now;
		return 0.0f;
	}
	if (sndal_lasttime <= 0.0)
	{
		sndal_lasttime = now;
		return 0.0f;
	}
	delta = now - sndal_lasttime;
	sndal_lasttime = now;
	if (delta < 0.0)
		delta = 0.0;
	else if (delta > 1.0)
		delta = 1.0;

	sndal_clockfrac += delta * snd_output.speed;
	elapsed = (int)sndal_clockfrac;
	if (elapsed <= 0)
		return (float)delta;
	sndal_clockfrac -= elapsed;
	paintedtime += elapsed;

	if (paintedtime > 0x40000000)
	{
		int wrap = 0x40000000;
		int i;

		paintedtime -= wrap;
		for (i = 0; i < total_channels; i++)
		{
			if (snd_channels[i].sfx)
				snd_channels[i].end -= wrap;
		}
	}
	return (float)delta;
}

static void SNDAL_StartPendingChannels (void)
{
	int i;

	for (i = 0; i < total_channels; i++)
	{
		channel_t *ch = &snd_channels[i];
		int        slot;

		if (!ch->sfx || (!ch->leftvol && !ch->rightvol) || sndal_binding[i] >= 0)
			continue;
		if (!ch->sfx->cache && !S_LoadSound (ch->sfx))
			continue;
		if (!SNDAL_IsLooping (ch->sfx->cache) && ch->end <= paintedtime)
		{
			ch->sfx = NULL;
			continue;
		}
		slot = SNDAL_AllocSource ();
		if (slot < 0)
			continue;
		sndal_sources[slot].channel = ch;
		sndal_sources[slot].index = i;
		sndal_binding[i] = slot;
		SNDAL_ConfigureSource (ch, slot);
	}
}

void SNDAL_Update (void)
{
	int i;

	if (!sndal_active)
		return;

	sndal_frame_dt = SNDAL_AdvanceClock ();
	SNDAL_UpdateListener ();
	if (sndal_efx.available)
	{
		QrAudioRoomProbe probe;
		QrAudioEfxConfig cfg;

		SNDAC_UpdateRoom (&probe, sndal_frame_dt);
		SNDAL_GetEfxConfig (&cfg);
		qrAudioEfxUpdateRoom (&sndal_efx, &probe, &cfg, sndal_frame_dt);
	}
	SNDAL_UpdateMusic ();
	SNDAL_StartPendingChannels ();

	for (i = 0; i < sndal_numsources; i++)
	{
		if (sndal_sources[i].channel)
			SNDAL_SyncSource (i);
	}
}

void SNDAL_ExtraUpdate (void)
{
	if (!sndal_active)
		return;
	SNDAL_UpdateMusic ();
}

int SNDAL_RawPosition (void)
{
	return sndal_rawpos;
}

qboolean SNDAL_HrtfEnabled (void)
{
	return (sndal_hrtf_status == ALC_HRTF_ENABLED_SOFT || sndal_hrtf_status == ALC_HRTF_HEADPHONES_DETECTED_SOFT ||
	        sndal_hrtf_status == ALC_HRTF_REQUIRED_SOFT) ? true : false;
}

const char *SNDAL_HrtfDatasetName (void)
{
	return sndal_hrtf_name[0] ? sndal_hrtf_name : "none";
}

const char *SNDAL_ResamplerName (void)
{
	return sndal_resampler_name[0] ? sndal_resampler_name : "default";
}

const char *SNDAL_DeviceName (void)
{
	if (!sndal_device)
		return NULL;
	if (alcIsExtensionPresent (NULL, "ALC_ENUMERATE_ALL_EXT") == ALC_TRUE)
		return alcGetString (sndal_device, ALC_ALL_DEVICES_SPECIFIER);
	return alcGetString (sndal_device, ALC_DEVICE_SPECIFIER);
}

qboolean SNDAL_EfxAvailable (void)
{
	return (sndal_active && sndal_efx.available) ? true : false;
}

void SNDAL_EfxStatus (QrAudioEfxStatus *out)
{
	qrAudioEfxGetStatus (&sndal_efx, out);
}

void SNDAL_BlockSound (void)
{
	int i;

	if (!sndal_active)
		return;

	sndal_blocked = true;
	if (sndal_has_pause_device)
	{
		sndal_pause_device (sndal_device);
		return;
	}

	for (i = 0; i < sndal_numsources; i++)
	{
		if (sndal_sources[i].channel)
			alSourcePause (sndal_sources[i].source);
	}
	if (sndal_music_source && sndal_music_queued > 0)
		alSourcePause (sndal_music_source);
}

void SNDAL_UnblockSound (void)
{
	if (!sndal_active)
		return;

	sndal_lasttime = Sys_DoubleTime ();
	sndal_blocked = false;
	if (sndal_has_pause_device)
	{
		sndal_resume_device (sndal_device);
		return;
	}
}

static ALCcontext *SNDAL_CreateDeviceContext (ALCdevice *device)
{
	ALCint               attrs[20];
	QrAudioContextConfig cfg = {0};
	char                 notice[256];
	int                  count;
	ALCcontext          *ctx;

	cfg.hrtf_mode = (int)s_openal_hrtf.value;
	cfg.hrtf_profile = (s_openal_hrtf_profile.string && s_openal_hrtf_profile.string[0]) ? s_openal_hrtf_profile.string : "neutral";
	cfg.sample_rate = (int)snd_mixspeed.value;
	cfg.request_efx = 1;
	cfg.max_aux_sends = 2;
	cfg.enable_limiter = 1;

	count = qrAudioBuildContextAttrs (device, &cfg, attrs, 20, notice, (int)sizeof (notice));
	if (notice[0])
		Con_Printf ("%s\n", notice);
	if (count < 0)
		return NULL;

	ctx = alcCreateContext (device, attrs);
	if (!ctx && cfg.sample_rate != 48000)
	{
		cfg.sample_rate = 48000;
		count = qrAudioBuildContextAttrs (device, &cfg, attrs, 20, notice, (int)sizeof (notice));
		if (count >= 0)
			ctx = alcCreateContext (device, attrs);
	}
	return ctx;
}

static qboolean SNDAL_InitContextCaps (void)
{
	ALCint frequency = 0;
	int    i;

	alGetError ();
	alDopplerFactor (0.0f);
	if (alIsExtensionPresent ("AL_SOFT_loop_points") != AL_TRUE)
	{
		Con_Printf ("OpenAL: AL_SOFT_loop_points is required\n");
		return false;
	}
	sndal_has_direct_channels = (alIsExtensionPresent ("AL_SOFT_direct_channels") == AL_TRUE) ? true : false;
	sndal_has_direct_channels_remix = (alIsExtensionPresent ("AL_SOFT_direct_channels_remix") == AL_TRUE) ? true : false;
	sndal_has_resampler = (alIsExtensionPresent ("AL_SOFT_source_resampler") == AL_TRUE) ? true : false;
	sndal_resampler = qrAudioSelectBestResampler (sndal_resampler_name, (int)sizeof (sndal_resampler_name));
	if (!sndal_resampler_name[0])
		q_strlcpy (sndal_resampler_name, "default", sizeof (sndal_resampler_name));

	alcGetIntegerv (sndal_device, ALC_FREQUENCY, 1, &frequency);
	snd_output.speed = (frequency > 0) ? (int)frequency : (int)snd_mixspeed.value;
	snd_output.channels = 2;
	snd_output.samplebits = 16;
	snd_output.ready = true;
	for (i = 0; i < MAX_CHANNELS; i++)
		sndal_binding[i] = -1;
	return true;
}

static qboolean SNDAL_InitMusicResources (void)
{
	sndeq_state_t zero_eq = {0};
	int           i;

	alGenSources (1, &sndal_music_source);
	if (!sndal_music_source)
		return false;
	alSourcei (sndal_music_source, AL_SOURCE_RELATIVE, AL_TRUE);
	alSource3f (sndal_music_source, AL_POSITION, 0.0f, 0.0f, 0.0f);
	alSourcef (sndal_music_source, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (sndal_music_source, AL_GAIN, 1.0f);
	if (sndal_has_direct_channels)
		alSourcei (sndal_music_source, AL_DIRECT_CHANNELS_SOFT, sndal_has_direct_channels_remix ? AL_REMIX_UNMATCHED_SOFT : AL_TRUE);

	alGenBuffers (SNDAL_MUSIC_BUFFERS, sndal_music_buffers);
	for (i = 0; i < SNDAL_MUSIC_BUFFERS; i++)
	{
		if (!sndal_music_buffers[i])
			return false;
		sndal_music_free[i] = sndal_music_buffers[i];
	}
	sndal_music_numfree = SNDAL_MUSIC_BUFFERS;
	sndal_music_queued = 0;
	sndal_rawpos = 0;
	sndal_clockfrac = 0.0;
	sndal_lasttime = Sys_DoubleTime ();
	sndal_music_eq = zero_eq;
	return true;
}

static qboolean SNDAL_InitSourcePool (void)
{
	int want = (int)s_openal_max_sources.value;
	int i;

	if (want < 1)
		want = 1;
	else if (want > MAX_CHANNELS)
		want = MAX_CHANNELS;

	sndal_numsources = 0;
	for (i = 0; i < want; i++)
	{
		ALuint source = 0;

		alGenSources (1, &source);
		if (alGetError () != AL_NO_ERROR || !source)
			break;
		alSourcef (source, AL_ROLLOFF_FACTOR, 0.0f);
		if (sndal_has_resampler && sndal_resampler >= 0)
			alSourcei (source, AL_SOURCE_RESAMPLER_SOFT, sndal_resampler);
		sndal_sources[sndal_numsources].source = source;
		sndal_sources[sndal_numsources].channel = NULL;
		sndal_sources[sndal_numsources].index = -1;
		sndal_sources[sndal_numsources].direct = false;
		sndal_numsources++;
	}
	if (!sndal_numsources)
		return false;

	qrAudioEfxInit (&sndal_efx, sndal_device, sndal_numsources);
	SNDAC_Reset ();
	for (i = 0; i < sndal_numsources; i++)
		qrAudioEfxConfigureSourceDefaults (&sndal_efx, sndal_sources[i].source);
	sndal_frame_dt = 0.0f;
	return true;
}

static void SNDAL_InitPauseAndHrtfInfo (ALboolean has_hrtf)
{
	sndal_has_pause_device = false;
	if (alcIsExtensionPresent (sndal_device, "ALC_SOFT_pause_device") == ALC_TRUE)
	{
		sndal_pause_device = (LPALCDEVICEPAUSESOFT)alcGetProcAddress (sndal_device, "alcDevicePauseSOFT");
		sndal_resume_device = (LPALCDEVICERESUMESOFT)alcGetProcAddress (sndal_device, "alcDeviceResumeSOFT");
		sndal_has_pause_device = (sndal_pause_device && sndal_resume_device) ? true : false;
	}

	sndal_hrtf_status = -1;
	sndal_hrtf_name[0] = '\0';
	if (has_hrtf == AL_TRUE)
	{
		ALCint status = -1;

		alcGetIntegerv (sndal_device, ALC_HRTF_STATUS_SOFT, 1, &status);
		sndal_hrtf_status = (int)status;
		if (SNDAL_HrtfEnabled ())
		{
			const char *hrtf_name = alcGetString (sndal_device, ALC_HRTF_SPECIFIER_SOFT);
			q_strlcpy (sndal_hrtf_name, (hrtf_name && hrtf_name[0]) ? hrtf_name : "unknown", sizeof (sndal_hrtf_name));
		}
	}
}

static void SNDAL_LogInitSummary (void)
{
	const char *version = (const char *)alGetString (AL_VERSION);
	const char *device = SNDAL_DeviceName ();

	Con_Printf ("OpenAL: %s, %s, %d sources\n", version ? version : "unknown", device ? device : "default device", sndal_numsources);
	Con_Printf ("OpenAL HRTF: %s\n", qrAudioHrtfStatusName (sndal_hrtf_status));
	if (SNDAL_HrtfEnabled ())
		Con_Printf ("OpenAL HRTF dataset: %s\n", sndal_hrtf_name);
	if (sndal_has_resampler && sndal_resampler >= 0)
		Con_Printf ("OpenAL resampler: %s\n", sndal_resampler_name);
	Con_Printf ("OpenAL EFX: %s\n", sndal_efx.available ? (sndal_efx.has_eax_reverb ? "available (EAXReverb)" : "available (Reverb)") : "unavailable");
}

qboolean SNDAL_Init (void)
{
	ALboolean has_hrtf;

	if (sndal_active)
		return true;

	qrAudioConfigureLocalHrtfPath ();
	sndal_device = alcOpenDevice (NULL);
	if (!sndal_device)
		goto fail;

	has_hrtf = alcIsExtensionPresent (sndal_device, "ALC_SOFT_HRTF");
	sndal_context = SNDAL_CreateDeviceContext (sndal_device);
	if (!sndal_context)
		goto fail;
	if (alcMakeContextCurrent (sndal_context) != ALC_TRUE)
	{
		alcDestroyContext (sndal_context);
		sndal_context = NULL;
		goto fail;
	}
	sndal_context_current = true;

	if (!SNDAL_InitContextCaps () || !SNDAL_InitMusicResources () || !SNDAL_InitSourcePool ())
		goto fail;

	SNDAL_InitPauseAndHrtfInfo (has_hrtf);
	sndal_active = true;
	SNDAL_LogInitSummary ();
	return true;

fail:
	Con_Printf ("OpenAL: initialization failed\n");
	SNDAL_Shutdown ();
	return false;
}

static void SNDAL_MusicShutdown (void)
{
	int i;

	if (sndal_music_source)
	{
		alSourceStop (sndal_music_source);
		alSourcei (sndal_music_source, AL_BUFFER, 0);
		alDeleteSources (1, &sndal_music_source);
		sndal_music_source = 0;
	}
	if (sndal_music_buffers[0])
	{
		alDeleteBuffers (SNDAL_MUSIC_BUFFERS, sndal_music_buffers);
		for (i = 0; i < SNDAL_MUSIC_BUFFERS; i++)
			sndal_music_buffers[i] = 0;
	}
	sndal_music_numfree = 0;
	sndal_music_queued = 0;
}

void SNDAL_Shutdown (void)
{
	int i;

	if (sndal_context_current)
	{
		SNDAL_StopAll ();
		qrAudioEfxShutdown (&sndal_efx);
		SNDAC_Reset ();
		SNDAL_DeleteBuffers ();
		SNDAL_MusicShutdown ();
		sndal_context_current = false;
		alcMakeContextCurrent (NULL);
	}

	if (sndal_context)
	{
		alcDestroyContext (sndal_context);
		sndal_context = NULL;
	}
	if (sndal_device)
	{
		alcCloseDevice (sndal_device);
		sndal_device = NULL;
	}

	for (i = 0; i < sndal_numsources; i++)
	{
		sndal_sources[i].source = 0;
		sndal_sources[i].channel = NULL;
		sndal_sources[i].index = -1;
		sndal_sources[i].started = false;
		sndal_sources[i].looping = false;
		sndal_sources[i].direct = false;
	}
	sndal_numsources = 0;
	for (i = 0; i < MAX_CHANNELS; i++)
		sndal_binding[i] = -1;
	sndal_numbuffers = 0;
	sndal_music_source = 0;
	sndal_music_paused = false;
	for (i = 0; i < SNDAL_MUSIC_BUFFERS; i++)
	{
		sndal_music_buffers[i] = 0;
		sndal_music_free[i] = 0;
	}
	snd_output.ready = false;
	snd_output.speed = 0;
	sndal_pause_device = NULL;
	sndal_resume_device = NULL;
	sndal_active = false;
	sndal_blocked = false;
	sndal_has_direct_channels = false;
	sndal_has_direct_channels_remix = false;
	sndal_has_resampler = false;
	sndal_has_pause_device = false;
	sndal_hrtf_status = -1;
	sndal_resampler = -1;
	sndal_hrtf_name[0] = '\0';
	sndal_resampler_name[0] = '\0';
	sndal_rawpos = 0;
	sndal_clockfrac = 0.0;
	sndal_lasttime = 0.0;
	sndal_frame_dt = 0.0f;
}
