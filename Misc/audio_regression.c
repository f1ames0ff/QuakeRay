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
// 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA.
//

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#define QUAKEDEFS_H
#undef NDEBUG

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32) && defined(_MSC_VER)
#include <crtdbg.h>
#endif

#include <qray/audio_acoustics.h>
#include <qray/audio_device.h>
#include <qray/audio_efx.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define MAX_QPATH    64
#define NUM_AMBIENTS 4
#define q_max(a, b)  ((a) > (b) ? (a) : (b))

typedef unsigned char byte;
typedef int           qboolean;
typedef float         vec_t;
typedef float         vec3_t[3];
enum
{
	false,
	true
};

typedef struct cvar_s
{
	const char *name;
	const char *string;
	int         flags;
	float       value;
	void (*callback) (struct cvar_s *);
} cvar_t;

typedef int SDL_mutex;
static SDL_mutex test_mutex;
SDL_mutex       *snd_mutex = &test_mutex;
static double    test_time = 1.0;
static int       com_filesize;
static struct
{
	int viewentity;
} cl;

static void SDL_LockMutex (SDL_mutex *mutex)
{
	(void)mutex;
}

static void SDL_UnlockMutex (SDL_mutex *mutex)
{
	(void)mutex;
}

static void *Mem_Alloc (size_t size)
{
	return calloc (1, size);
}

static void Mem_Free (void *ptr)
{
	free (ptr);
}

static void Con_Printf (const char *fmt, ...)
{
	va_list args;

	va_start (args, fmt);
	vprintf (fmt, args);
	va_end (args);
}

static void Con_DPrintf2 (const char *fmt, ...)
{
	(void)fmt;
}

static void Sys_Error (const char *fmt, ...)
{
	(void)fmt;
	abort ();
}

static double Sys_DoubleTime (void)
{
	return test_time;
}

static short LittleShort (short value)
{
	return value;
}

static void VectorSubtract (const vec3_t a, const vec3_t b, vec3_t out)
{
	int i;

	for (i = 0; i < 3; i++)
		out[i] = a[i] - b[i];
}

static float VectorLength (const vec3_t v)
{
	return sqrtf (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

static void q_strlcpy (char *dst, const char *src, size_t size)
{
	size_t i = 0;

	if (!dst || !size)
		return;
	if (src)
	{
		while (i + 1 < size && src[i] != '\0')
		{
			dst[i] = src[i];
			i++;
		}
	}
	dst[i] = '\0';
}

static void q_strlcat (char *dst, const char *src, size_t size)
{
	size_t n;

	if (!dst || !size)
		return;
	n = strlen (dst);
	if (n < size)
		q_strlcpy (dst + n, src, size - n);
}

static byte *COM_LoadFile (const char *name, void *unused)
{
	(void)name;
	(void)unused;
	return NULL;
}

#include "../Quake/q_sound.h"
void S_LockSoundMutex (void) {}
void S_UnlockSoundMutex (void) {}
qboolean S_IsMutexHeld (void) { return false; }
#include "../Quake/snd_mem.c"
#include "../Quake/snd_openal.c"

channel_t             snd_channels[MAX_CHANNELS];
int                   total_channels;
int                   paintedtime;
int                   s_rawend;
portable_samplepair_t s_rawsamples[MAX_RAW_SAMPLES];
vec3_t                listener_origin;
vec3_t                listener_forward = {1, 0, 0};
vec3_t                listener_right = {0, -1, 0};
vec3_t                listener_up = {0, 0, 1};
cvar_t                snd_mixspeed = {"snd_mixspeed", "48000", 0, 48000, NULL};
cvar_t                sfxvolume = {"volume", "0.7", 0, 0.7f, NULL};
cvar_t                loadas8bit;
cvar_t                bgmvolume;
cvar_t                s_openal_hrtf = {"s_openal_hrtf", "1", 0, 1, NULL};
cvar_t                s_openal_hrtf_profile = {"s_openal_hrtf_profile", "neutral", 0, 0, NULL};
cvar_t                s_openal_max_sources = {"s_openal_max_sources", "8", 0, 8, NULL};
cvar_t                s_efx = {"s_efx", "1", 0, 1, NULL};
cvar_t                s_efx_reverb_gain = {"s_efx_reverb_gain", "0.35", 0, 0.35f, NULL};
cvar_t                s_efx_occlusion = {"s_efx_occlusion", "1", 0, 1, NULL};
cvar_t                s_efx_underwater = {"s_efx_underwater", "1", 0, 1, NULL};

void SNDAC_Reset (void) {}

void SNDAC_UpdateRoom (QrAudioRoomProbe *out_probe, float dt)
{
	QrAudioRoomProbe zero = {0};

	(void)dt;
	if (!out_probe)
		return;
	*out_probe = zero;
	out_probe->mean_dist_m = 6.0f;
	out_probe->median_dist_m = 6.0f;
	out_probe->valid = 1;
}

void SNDAC_EvalSource (int channel_index, const channel_t *ch, float dt, qboolean force_eval, QrAudioSourceAcoustic *out_ac)
{
	QrAudioSourceAcoustic zero = {0};

	(void)dt;
	(void)force_eval;
	if (!out_ac)
		return;
	*out_ac = zero;
	if (!ch)
		return;
	out_ac->is_ambient = (channel_index >= 0 && channel_index < NUM_AMBIENTS) ? 1 : 0;
	out_ac->is_ui = ch->is_ui ? 1 : 0;
	out_ac->is_first_person = (!out_ac->is_ambient && !out_ac->is_ui && ch->entnum == cl.viewentity) ? 1 : 0;
	if (!out_ac->is_ambient && !out_ac->is_ui && !out_ac->is_first_person)
	{
		sndac_sound_class_t sound_class = SNDAC_ClassifySound (ch->sfx ? ch->sfx->name : NULL);
		out_ac->reverb_weight = SNDAC_ReverbWeight (sound_class);
		out_ac->is_explosive = (sound_class == SNDAC_CLASS_EXPLOSION) ? 1 : 0;
	}
}

void SNDAC_ReleaseChannel (int channel_index)
{
	(void)channel_index;
}

static void TestResampling (void)
{
	const int rates[] = {11025, 22050, 48000};
	int       r;

	snd_output.speed = 48000;
	for (r = 0; r < (int)(sizeof (rates) / sizeof (rates[0])); r++)
	{
		int          input_rate = rates[r];
		int          input_samples = input_rate;
		byte        *input8 = (byte *)Mem_Alloc ((size_t)input_samples);
		short       *input16 = (short *)Mem_Alloc ((size_t)input_samples * sizeof (short));
		sfx_t        sfx = {0};
		signed char *out8;
		short       *out16;
		int          i;

		for (i = 0; i < input_samples; i++)
		{
			input8[i] = (byte)(i % 256);
			input16[i] = (short)((i % 2000) - 1000);
		}

		sfx.cache = (sfxcache_t *)Mem_Alloc (sizeof (sfxcache_t) + (size_t)input_samples);
		sfx.cache->length = input_samples;
		sfx.cache->loopstart = input_rate / 2;
		ResampleSfx (&sfx, input_rate, 1, input8);
		assert (sfx.cache->length == input_samples);
		assert (sfx.cache->speed == input_rate);
		assert (sfx.cache->width == 1);
		assert (sfx.cache->loopstart == input_rate / 2);
		out8 = (signed char *)sfx.cache->data;
		for (i = 0; i < input_samples; i++)
			assert (out8[i] == (signed char)((int)input8[i] - 128));
		Mem_Free (sfx.cache);

		sfx.cache = (sfxcache_t *)Mem_Alloc (sizeof (sfxcache_t) + (size_t)input_samples * sizeof (short));
		sfx.cache->length = input_samples;
		sfx.cache->loopstart = input_rate / 3;
		ResampleSfx (&sfx, input_rate, 2, (byte *)input16);
		assert (sfx.cache->length == input_samples);
		assert (sfx.cache->speed == input_rate);
		assert (sfx.cache->width == 2);
		assert (sfx.cache->loopstart == input_rate / 3);
		out16 = (short *)sfx.cache->data;
		for (i = 0; i < input_samples; i++)
			assert (out16[i] == input16[i]);
		Mem_Free (sfx.cache);

		Mem_Free (input8);
		Mem_Free (input16);
	}
	puts ("SFX native rate: 11025/22050/48000 Hz 8/16-bit native preservation (no ZOH upsampling) passed");
}

static sfxcache_t *AllocTestSfxCache (int length, int speed, int width)
{
	sfxcache_t *sc = (sfxcache_t *)Mem_Alloc (sizeof (sfxcache_t) + (size_t)length * (size_t)width);

	assert (sc != NULL);
	sc->length = length;
	sc->speed = speed;
	sc->width = width;
	sc->loopstart = -1;
	return sc;
}

static int TestBackendChannels (sfx_t *sfx_world, sfx_t *sfx_fp)
{
	channel_t *ch_world = &snd_channels[NUM_AMBIENTS];
	channel_t *ch_fp = &snd_channels[NUM_AMBIENTS + 1];
	channel_t  zero_ch = {0};
	ALint      offset = 0;
	ALint      direct_mode = 0;
	int        slot, fp_slot;

	*ch_world = zero_ch;
	ch_world->sfx = sfx_world;
	ch_world->entnum = 2;
	ch_world->end = 48000;
	ch_world->master_vol = 200;
	paintedtime = 12000;
	SNDAL_StartChannel (ch_world);
	slot = sndal_binding[NUM_AMBIENTS];
	assert (slot >= 0);
	assert (!sndal_sources[slot].direct);
	alGetSourcei (sndal_sources[slot].source, AL_SAMPLE_OFFSET, &offset);
	assert (offset >= 12000);
	if (sndal_has_direct_channels)
	{
		alGetSourcei (sndal_sources[slot].source, AL_DIRECT_CHANNELS_SOFT, &direct_mode);
		assert (direct_mode == AL_FALSE);
	}

	*ch_fp = zero_ch;
	ch_fp->sfx = sfx_fp;
	ch_fp->entnum = 1;
	ch_fp->end = 48000;
	ch_fp->master_vol = 200;
	SNDAL_StartChannel (ch_fp);
	fp_slot = sndal_binding[NUM_AMBIENTS + 1];
	assert (fp_slot >= 0);
	if (sndal_has_direct_channels)
	{
		assert (sndal_sources[fp_slot].direct);
		alGetSourcei (sndal_sources[fp_slot].source, AL_DIRECT_CHANNELS_SOFT, &direct_mode);
		assert (direct_mode != AL_FALSE);
		assert (sndal_buffers[1].direct_buffer != 0);
	}
	SNDAL_StopChannel (ch_fp);
	return slot;
}

static void TestBackendClockAndMusic (int slot, sfx_t *sfx_world)
{
	channel_t *ch_world = &snd_channels[NUM_AMBIENTS];
	ALint      state = 0;
	ALint      points[2] = {0, 0};
	ALfloat    orientation[6] = {0};
	int        before;

	SNDAL_BlockSound ();
	before = paintedtime;
	test_time += 10;
	SNDAL_AdvanceClock ();
	assert (paintedtime == before);
	SNDAL_UnblockSound ();
	test_time += 0.01;
	SNDAL_AdvanceClock ();
	assert (paintedtime - before >= 479 && paintedtime - before <= 481);

	sndal_has_pause_device = false;
	SNDAL_BlockSound ();
	alGetSourcei (sndal_sources[slot].source, AL_SOURCE_STATE, &state);
	assert (state == AL_PAUSED);
	before = paintedtime;
	test_time += 10;
	SNDAL_UnblockSound ();
	SNDAL_AdvanceClock ();
	assert (paintedtime == before);

	s_rawend = SNDAL_MUSIC_SAMPLES * 2;
	SNDAL_UpdateMusic ();
	assert (sndal_music_queued == 2);
	SNDAL_PauseMusic (true);
	SNDAL_UpdateMusic ();
	alGetSourcei (sndal_music_source, AL_SOURCE_STATE, &state);
	assert (state == AL_PAUSED);
	SNDAL_PauseMusic (false);
	SNDAL_UpdateMusic ();
	alGetSourcei (sndal_music_source, AL_SOURCE_STATE, &state);
	assert (state == AL_PLAYING);
	SNDAL_ClearMusic ();
	alGetSourcei (sndal_music_source, AL_BUFFERS_QUEUED, &state);
	assert (state == 0 && sndal_rawpos == 0);

	SNDAL_StopChannel (ch_world);
	sfx_world->cache->loopstart = 12000;
	SNDAL_ClearAll ();
	ch_world->pos = 0;
	SNDAL_StartChannel (ch_world);
	slot = sndal_binding[NUM_AMBIENTS];
	assert (slot >= 0);
	alGetBufferiv (sndal_buffers[0].buffer, AL_LOOP_POINTS_SOFT, points);
	assert (points[0] == 12000 && points[1] == 48000);
	SNDAL_UpdateListener ();
	alGetListenerfv (AL_ORIENTATION, orientation);
	assert (orientation[0] == 1 && orientation[2] == 0 && orientation[5] == 1);
	assert (alGetError () == AL_NO_ERROR);
}

static void TestBackendProfiles (void)
{
	channel_t zero_ch = {0};
	qboolean  ok;
	int       i;

	for (i = 0; i < MAX_CHANNELS; i++)
		snd_channels[i] = zero_ch;

	s_openal_hrtf_profile.string = "kemar";
	ok = SNDAL_Init ();
	assert (ok);
	assert (SNDAL_HrtfEnabled ());
	assert (!strcmp (SNDAL_HrtfDatasetName (), "Built-In HRTF"));
	SNDAL_Shutdown ();

	s_openal_hrtf_profile.string = "nonexistent-hrtf-dataset";
	ok = SNDAL_Init ();
	assert (ok);
	assert (SNDAL_HrtfEnabled ());
	assert (!strcmp (SNDAL_HrtfDatasetName (), "Built-In HRTF"));
	SNDAL_Shutdown ();

	s_openal_hrtf.value = 0;
	s_openal_hrtf_profile.string = "neutral";
	ok = SNDAL_Init ();
	assert (ok);
	assert (!SNDAL_HrtfEnabled ());
	SNDAL_Shutdown ();
	s_openal_hrtf.value = 1;
}

static void TestBackend (void)
{
	sfx_t    sfx_world = {0};
	sfx_t    sfx_fp = {0};
	qboolean ok;
	int      slot;

	cl.viewentity = 1;
	s_openal_hrtf.value = 1.0f;
	s_openal_hrtf_profile.string = "neutral";
	ok = SNDAL_Init ();
	assert (ok);
	assert (SNDAL_HrtfEnabled ());
	assert (!strcmp (SNDAL_HrtfDatasetName (), "quakeray-neutral"));
	assert (!strcmp (alcGetString (sndal_device, ALC_HRTF_SPECIFIER_SOFT), "quakeray-neutral"));

	sfx_world.cache = AllocTestSfxCache (48000, 48000, 2);
	sfx_fp.cache = AllocTestSfxCache (48000, 48000, 2);
	slot = TestBackendChannels (&sfx_world, &sfx_fp);
	TestBackendClockAndMusic (slot, &sfx_world);
	SNDAL_Shutdown ();
	Mem_Free (sfx_world.cache);
	Mem_Free (sfx_fp.cache);

	TestBackendProfiles ();
	puts ("OpenAL: neutral/kemar/fallback selection, 1st-person direct buffer, HRTF on/off, delayed SFX, paused clock, music pause/resume/flush and restart passed");
}

#ifndef ALC_FORMAT_CHANNELS_SOFT
#define ALC_FORMAT_CHANNELS_SOFT 0x1990
#define ALC_FORMAT_TYPE_SOFT     0x1991
#define ALC_STEREO_SOFT          0x1501
#define ALC_FLOAT_SOFT           0x1406
typedef ALCdevice *(ALC_APIENTRY *LPALCLOOPBACKOPENDEVICESOFT) (const ALCchar *deviceName);
typedef void (ALC_APIENTRY *LPALCRENDERSAMPLESSOFT) (ALCdevice *device, ALCvoid *buffer, ALCsizei samples);
#endif

typedef struct
{
	ALCdevice             *device;
	ALCcontext            *context;
	LPALCRENDERSAMPLESSOFT render_samples;
} loopback_ctx_t;

typedef struct
{
	ALenum      format;
	const void *pcm;
	ALsizei     bytes;
	ALsizei     rate;
	ALfloat     pos[3];
	ALint       relative;
	ALfloat     gain;
	ALint       direct_mode;
	ALint       resampler_id;
	int         frames;
} reg_source_spec_t;

typedef struct
{
	reg_source_spec_t            src;
	const QrAudioRoomProbe      *probe;
	const QrAudioSourceAcoustic *ac;
	const QrAudioEfxConfig      *cfg;
} reg_efx_spec_t;

typedef struct
{
	const char             *sfx_name;
	float                   dist_m;
	float                   occlusion;
	const QrAudioRoomProbe *probe;
	const QrAudioEfxConfig *cfg;
	const short            *pcm;
	int                     burst_frames;
	int                     total_frames;
} reg_class_spec_t;

static void OpenLoopback (loopback_ctx_t *lb, int hrtf_mode, const char *profile, int use_limiter)
{
	LPALCLOOPBACKOPENDEVICESOFT open_loopback;
	ALCint                      attrs[24];
	ALCint                      extra_attrs[16];
	QrAudioContextConfig        cfg = {hrtf_mode, profile, 48000, 1, 2, use_limiter};
	loopback_ctx_t              zero = {0};
	char                        notice[256];
	int                         extra_count;
	int                         i;

	qrAudioConfigureLocalHrtfPath ();
	*lb = zero;
	open_loopback = (LPALCLOOPBACKOPENDEVICESOFT)alcGetProcAddress (NULL, "alcLoopbackOpenDeviceSOFT");
	lb->render_samples = (LPALCRENDERSAMPLESSOFT)alcGetProcAddress (NULL, "alcRenderSamplesSOFT");
	assert (open_loopback && lb->render_samples);

	lb->device = open_loopback (NULL);
	assert (lb->device != NULL);

	extra_count = qrAudioBuildContextAttrs (lb->device, &cfg, extra_attrs, 16, notice, (int)sizeof (notice));
	assert (extra_count >= 0);

	attrs[0] = ALC_FORMAT_CHANNELS_SOFT;
	attrs[1] = ALC_STEREO_SOFT;
	attrs[2] = ALC_FORMAT_TYPE_SOFT;
	attrs[3] = ALC_FLOAT_SOFT;
	for (i = 0; i <= extra_count; i++)
		attrs[4 + i] = extra_attrs[i];

	lb->context = alcCreateContext (lb->device, attrs);
	assert (lb->context != NULL);
	assert (alcMakeContextCurrent (lb->context) == ALC_TRUE);
	alDopplerFactor (0.0f);
	alGetError ();

	if (hrtf_mode)
	{
		ALCint status = -1;

		alcGetIntegerv (lb->device, ALC_HRTF_STATUS_SOFT, 1, &status);
		assert (status == ALC_HRTF_ENABLED_SOFT || status == ALC_HRTF_HEADPHONES_DETECTED_SOFT || status == ALC_HRTF_REQUIRED_SOFT);
		if (profile)
			assert (!strcmp (alcGetString (lb->device, ALC_HRTF_SPECIFIER_SOFT), profile));
	}
}

static void CloseLoopback (loopback_ctx_t *lb)
{
	loopback_ctx_t zero = {0};

	alcMakeContextCurrent (NULL);
	if (lb->context)
		alcDestroyContext (lb->context);
	if (lb->device)
		alcCloseDevice (lb->device);
	*lb = zero;
}

static double ComputeDftAmp (const float *stereo, int channel, int start_frame, int num_frames, double freq, int sample_rate)
{
	double re = 0.0, im = 0.0;
	double step = 2.0 * M_PI * freq / sample_rate;
	int    n;

	for (n = 0; n < num_frames; n++)
	{
		double s = stereo[(start_frame + n) * 2 + channel];
		double ang = step * n;

		re += s * cos (ang);
		im -= s * sin (ang);
	}
	return 2.0 * sqrt (re * re + im * im) / num_frames;
}

static double AmpToDb (double amp)
{
	return 20.0 * log10 (amp > 1e-12 ? amp : 1e-12);
}

static void RenderOneSource (loopback_ctx_t *lb, const reg_source_spec_t *spec, float *out_stereo)
{
	ALuint buf = 0;
	ALuint src = 0;

	alGenBuffers (1, &buf);
	alGenSources (1, &src);
	alBufferData (buf, spec->format, spec->pcm, spec->bytes, spec->rate);
	alSourcei (src, AL_BUFFER, (ALint)buf);
	alSourcei (src, AL_SOURCE_RELATIVE, spec->relative);
	alSource3f (src, AL_POSITION, spec->pos[0], spec->pos[1], spec->pos[2]);
	alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (src, AL_GAIN, spec->gain);
	if (spec->direct_mode != 0 && alIsExtensionPresent ("AL_SOFT_direct_channels") == AL_TRUE)
		alSourcei (src, AL_DIRECT_CHANNELS_SOFT, spec->direct_mode);
	if (spec->resampler_id >= 0 && alIsExtensionPresent ("AL_SOFT_source_resampler") == AL_TRUE)
		alSourcei (src, AL_SOURCE_RESAMPLER_SOFT, spec->resampler_id);
	assert (alGetError () == AL_NO_ERROR);

	alSourcePlay (src);
	lb->render_samples (lb->device, out_stereo, spec->frames);
	alSourceStop (src);
	alDeleteSources (1, &src);
	alDeleteBuffers (1, &buf);
}

static void TestFirstPersonDirectBypass (void)
{
	const double      tones[4] = {60.0, 120.0, 1000.0, 4000.0};
	const int         frames = 9600;
	const int         win_start = 2400;
	const int         win_len = 4800;
	short            *stereo_pcm = (short *)Mem_Alloc ((size_t)frames * 2u * sizeof (short));
	float            *out_on = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_off = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	loopback_ctx_t    lb;
	reg_source_spec_t spec = {AL_FORMAT_STEREO16, stereo_pcm, (ALsizei)(frames * 4), 48000, {0, 0, 0}, AL_TRUE, 0.5f, AL_TRUE, -1, frames};
	double            max_lr_diff = 0.0;
	int               i, t;

	for (i = 0; i < frames; i++)
	{
		double s = 0.0;
		for (t = 0; t < 4; t++)
			s += 4000.0 * sin (2.0 * M_PI * tones[t] * i / 48000.0);
		stereo_pcm[i * 2] = (short)s;
		stereo_pcm[i * 2 + 1] = (short)s;
	}

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	if (alIsExtensionPresent ("AL_SOFT_direct_channels_remix") == AL_TRUE)
		spec.direct_mode = AL_REMIX_UNMATCHED_SOFT;
	RenderOneSource (&lb, &spec, out_on);
	CloseLoopback (&lb);

	OpenLoopback (&lb, 0, NULL, 0);
	RenderOneSource (&lb, &spec, out_off);
	CloseLoopback (&lb);

	for (i = win_start; i < win_start + win_len; i++)
	{
		double d = fabs ((double)out_on[i * 2] - (double)out_on[i * 2 + 1]);
		if (d > max_lr_diff)
			max_lr_diff = d;
	}
	assert (max_lr_diff < 1e-5);

	for (t = 0; t < 4; t++)
	{
		double a_on_l = ComputeDftAmp (out_on, 0, win_start, win_len, tones[t], 48000);
		double a_on_r = ComputeDftAmp (out_on, 1, win_start, win_len, tones[t], 48000);
		double a_off_l = ComputeDftAmp (out_off, 0, win_start, win_len, tones[t], 48000);
		double a_off_r = ComputeDftAmp (out_off, 1, win_start, win_len, tones[t], 48000);

		assert (fabs (AmpToDb (a_on_l) - AmpToDb (a_off_l)) < 0.1);
		assert (fabs (AmpToDb (a_on_r) - AmpToDb (a_off_r)) < 0.1);
	}

	Mem_Free (stereo_pcm);
	Mem_Free (out_on);
	Mem_Free (out_off);
	puts ("Loopback: 1st-person direct stereo bypass (HRTF ON vs OFF within +/-0.1 dB, L==R) passed");
}

static int ComputeRegItdLag (loopback_ctx_t *lb)
{
	const int         imp_frames = 4096;
	short            *imp = (short *)Mem_Alloc ((size_t)imp_frames * sizeof (short));
	float            *imp_out = (float *)Mem_Alloc ((size_t)imp_frames * 2u * sizeof (float));
	reg_source_spec_t s_imp = {AL_FORMAT_MONO16, imp, (ALsizei)(imp_frames * 2), 48000, {-1.0f, 0, 0}, AL_TRUE, 0.5f, 0, -1, imp_frames};
	double            best_corr = -1.0;
	int               best_lag = 0;
	int               lag, i;

	imp[1000] = 30000;
	RenderOneSource (lb, &s_imp, imp_out);
	for (lag = -48; lag <= 48; lag++)
	{
		double corr = 0.0;
		for (i = 200; i < imp_frames - 200; i++)
			corr += (double)imp_out[i * 2] * (double)imp_out[(i + lag) * 2 + 1];
		if (corr > best_corr)
		{
			best_corr = corr;
			best_lag = lag;
		}
	}
	Mem_Free (imp);
	Mem_Free (imp_out);
	return best_lag;
}

static void TestNeutralHrtfBassAndSpatial (void)
{
	const double      freqs[5] = {60.0, 120.0, 1000.0, 2000.0, 4000.0};
	const int         frames = 9600;
	const int         win_start = 2400;
	const int         win_len = 4800;
	const double      unity_db = AmpToDb ((4000.0 / 32768.0) * 0.5 / sqrt (2.0));
	short            *mono_pcm = (short *)Mem_Alloc ((size_t)frames * sizeof (short));
	float            *out_front = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_kemar = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_off = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_left = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_right = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_back = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	loopback_ctx_t    lb;
	reg_source_spec_t s_front = {AL_FORMAT_MONO16, mono_pcm, (ALsizei)(frames * 2), 48000, {0, 0, -1.0f}, AL_TRUE, 0.5f, 0, -1, frames};
	reg_source_spec_t s_left = {AL_FORMAT_MONO16, mono_pcm, (ALsizei)(frames * 2), 48000, {-1.0f, 0, 0}, AL_TRUE, 0.5f, 0, -1, frames};
	reg_source_spec_t s_right = {AL_FORMAT_MONO16, mono_pcm, (ALsizei)(frames * 2), 48000, {1.0f, 0, 0}, AL_TRUE, 0.5f, 0, -1, frames};
	reg_source_spec_t s_back = {AL_FORMAT_MONO16, mono_pcm, (ALsizei)(frames * 2), 48000, {0, 0, 1.0f}, AL_TRUE, 0.5f, 0, -1, frames};
	double            db_n60, db_n120, db_n2k, db_k60, db_o60, db_o2k, ild_sum = 0.0, back_energy = 0.0;
	int               i, f;

	for (i = 0; i < frames; i++)
	{
		double s = 0.0;
		for (f = 0; f < 5; f++)
			s += 4000.0 * sin (2.0 * M_PI * freqs[f] * i / 48000.0);
		mono_pcm[i] = (short)s;
	}

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	RenderOneSource (&lb, &s_front, out_front);
	RenderOneSource (&lb, &s_left, out_left);
	RenderOneSource (&lb, &s_right, out_right);
	RenderOneSource (&lb, &s_back, out_back);
	assert (ComputeRegItdLag (&lb) > 14);
	CloseLoopback (&lb);

	OpenLoopback (&lb, 1, "Built-In HRTF", 0);
	RenderOneSource (&lb, &s_front, out_kemar);
	CloseLoopback (&lb);

	OpenLoopback (&lb, 0, NULL, 0);
	RenderOneSource (&lb, &s_front, out_off);
	CloseLoopback (&lb);

	db_n60 = AmpToDb (ComputeDftAmp (out_front, 0, win_start, win_len, 60.0, 48000));
	db_n120 = AmpToDb (ComputeDftAmp (out_front, 0, win_start, win_len, 120.0, 48000));
	db_n2k = AmpToDb (ComputeDftAmp (out_front, 0, win_start, win_len, 2000.0, 48000));
	db_k60 = AmpToDb (ComputeDftAmp (out_kemar, 0, win_start, win_len, 60.0, 48000));
	db_o60 = AmpToDb (ComputeDftAmp (out_off, 0, win_start, win_len, 60.0, 48000));
	db_o2k = AmpToDb (ComputeDftAmp (out_off, 0, win_start, win_len, 2000.0, 48000));

	assert (fabs (db_n60 - unity_db) < 1.0 && fabs (db_n120 - unity_db) < 1.0);
	assert (fabs ((db_n60 - db_n2k) - (db_o60 - db_o2k)) < 1.5);
	assert (fabs ((db_n120 - db_n2k) - (db_o60 - db_o2k)) < 1.5);
	assert (db_n60 - db_k60 > 8.0);

	for (f = 2; f < 5; f++)
		ild_sum += AmpToDb (ComputeDftAmp (out_left, 0, win_start, win_len, freqs[f], 48000)) -
		           AmpToDb (ComputeDftAmp (out_left, 1, win_start, win_len, freqs[f], 48000));
	assert (ild_sum / 3.0 > 2.0);

	for (f = 0; f < 5; f++)
	{
		if (f == 1)
			continue;
		assert (fabs (AmpToDb (ComputeDftAmp (out_left, 0, win_start, win_len, freqs[f], 48000)) -
		              AmpToDb (ComputeDftAmp (out_right, 1, win_start, win_len, freqs[f], 48000))) < 0.25);
		assert (fabs (AmpToDb (ComputeDftAmp (out_left, 1, win_start, win_len, freqs[f], 48000)) -
		              AmpToDb (ComputeDftAmp (out_right, 0, win_start, win_len, freqs[f], 48000))) < 0.25);
	}

	for (i = 0; i < frames * 2; i++)
	{
		assert (isfinite (out_front[i]) && fabsf (out_front[i]) < 1.0f);
		assert (isfinite (out_left[i]) && fabsf (out_left[i]) < 1.0f);
		assert (isfinite (out_back[i]) && fabsf (out_back[i]) < 1.0f);
		back_energy += (double)out_back[i] * out_back[i];
	}
	assert (back_energy > 0.0);

	Mem_Free (mono_pcm);
	Mem_Free (out_front);
	Mem_Free (out_kemar);
	Mem_Free (out_off);
	Mem_Free (out_left);
	Mem_Free (out_right);
	Mem_Free (out_back);
	printf ("Loopback: neutral HRTF bass (60Hz %+.2f dB vs KEMAR %+.2f dB), ILD (%+.2f dB), ITD and symmetry passed\n",
	        db_n60 - unity_db, db_k60 - unity_db, ild_sum / 3.0);
}

static void TestNativeRateAntiAliasing (void)
{
	const int         in_rate = 11025;
	const int         in_samples = 4410;
	const int         frames = 9600;
	const double      alias_freqs[4] = {9025.0, 13025.0, 20050.0, 22050.0};
	short            *pcm = (short *)Mem_Alloc ((size_t)in_samples * sizeof (short));
	float            *out = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	loopback_ctx_t    lb;
	reg_source_spec_t spec = {AL_FORMAT_MONO16, pcm, (ALsizei)(in_samples * 2), in_rate, {-1.0f, 0, 0}, AL_TRUE, 0.5f, 0, -1, frames};
	char              res_name[64];
	double            fund_db, worst_alias_db = -200.0, hf_power = 0.0, hf_rms_db;
	int               i, k;

	for (i = 0; i < in_samples; i++)
		pcm[i] = (short)(16000.0 * sin (2.0 * M_PI * 2000.0 * i / in_rate));

	OpenLoopback (&lb, 0, NULL, 0);
	spec.resampler_id = qrAudioSelectBestResampler (res_name, (int)sizeof (res_name));
	RenderOneSource (&lb, &spec, out);
	CloseLoopback (&lb);

	fund_db = AmpToDb (ComputeDftAmp (out, 0, 2400, 4800, 2000.0, 48000));
	for (i = 0; i < 4; i++)
	{
		double adb = AmpToDb (ComputeDftAmp (out, 0, 2400, 4800, alias_freqs[i], 48000));
		if (adb > worst_alias_db)
			worst_alias_db = adb;
	}
	for (k = 600; k <= 2350; k += 10)
	{
		double a = ComputeDftAmp (out, 0, 2400, 4800, (double)k * 10.0, 48000);
		hf_power += a * a;
	}
	hf_rms_db = 10.0 * log10 (hf_power > 1e-24 ? hf_power : 1e-24);

	assert (fund_db - worst_alias_db >= 35.0);
	assert (fund_db - hf_rms_db >= 35.0);

	Mem_Free (pcm);
	Mem_Free (out);
	printf ("Loopback: 11025->48000 resampler anti-aliasing (suppression %.1f dB > 6 kHz) passed\n", fund_db - worst_alias_db);
}

static void TestTimingAcrossSampleRates (void)
{
	const int rates[3] = {11025, 22050, 48000};
	int       r;

	snd_output.speed = 48000;
	assert (S_SamplesToOutputTicks (11025, 11025) == 48000);
	assert (S_OutputTicksToSamples (48000, 11025) == 11025);
	assert (S_OutputTicksToSamples (24000, 11025) == 5512);
	assert (S_SamplesToOutputTicks (22050, 22050) == 48000);
	assert (S_OutputTicksToSamples (12000, 22050) == 5512);
	assert (S_SamplesToOutputTicks (48000, 48000) == 48000);

	cl.viewentity = 1;
	s_openal_hrtf.value = 1.0f;
	s_openal_hrtf_profile.string = "neutral";
	{
		qboolean ok = SNDAL_Init ();
		assert (ok);
	}

	for (r = 0; r < 3; r++)
	{
		int        rate = rates[r];
		sfx_t      sfx = {0};
		channel_t *ch = &snd_channels[NUM_AMBIENTS];
		channel_t  zero_ch = {0};
		ALint      offset = 0;
		ALint      points[2] = {0, 0};
		int        slot;
		int        expected_pos = S_OutputTicksToSamples (12000, rate);

		sfx.cache = AllocTestSfxCache (rate, rate, 2);

		*ch = zero_ch;
		ch->sfx = &sfx;
		ch->entnum = 2;
		ch->master_vol = 200;
		ch->end = S_SamplesToOutputTicks (rate, rate);
		paintedtime = 12000;
		SNDAL_StartChannel (ch);
		slot = sndal_binding[NUM_AMBIENTS];
		assert (slot >= 0 && abs (ch->pos - expected_pos) <= 1);
		alGetSourcei (sndal_sources[slot].source, AL_SAMPLE_OFFSET, &offset);
		assert (offset >= expected_pos && offset < rate);
		SNDAL_StopChannel (ch);

		SNDAL_ClearAll ();
		sfx.cache->loopstart = rate / 4;
		ch->pos = 0;
		ch->end = S_SamplesToOutputTicks (rate, rate);
		paintedtime = 0;
		SNDAL_StartChannel (ch);
		slot = sndal_binding[NUM_AMBIENTS];
		assert (slot >= 0);
		alGetBufferiv (sndal_buffers[0].buffer, AL_LOOP_POINTS_SOFT, points);
		assert (points[0] == rate / 4 && points[1] == rate);
		paintedtime = 24000;
		SNDAL_SyncSource (slot);
		assert (ch->end >= paintedtime && ch->end <= paintedtime + 48000);
		SNDAL_StopChannel (ch);
		SNDAL_ClearAll ();

		Mem_Free (sfx.cache);
	}

	SNDAL_Shutdown ();
	{
		channel_t zero_ch = {0};
		int       i;

		for (i = 0; i < MAX_CHANNELS; i++)
			snd_channels[i] = zero_ch;
	}
	puts ("Timing: sample-to-tick conversion, AL_SAMPLE_OFFSET and AL_LOOP_POINTS_SOFT across 11025/22050/48000 Hz passed");
}

static void TestLimiterTransparency (void)
{
	const int         frames = 9600;
	const int         win_start = 2400;
	const int         win_len = 4800;
	const double      ref_scale = pow (10.0, -12.0 / 20.0);
	short            *stereo_pcm = (short *)Mem_Alloc ((size_t)frames * 2u * sizeof (short));
	float            *out_full = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float            *out_ref = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	loopback_ctx_t    lb;
	reg_source_spec_t s_full = {AL_FORMAT_STEREO16, stereo_pcm, (ALsizei)(frames * 4), 48000, {0, 0, 0}, AL_TRUE, 0.5f, AL_TRUE, -1, frames};
	reg_source_spec_t s_ref = {AL_FORMAT_STEREO16, stereo_pcm, (ALsizei)(frames * 4), 48000, {0, 0, 0}, AL_TRUE, (ALfloat)(0.5 * ref_scale), AL_TRUE, -1, frames};
	double            peak_full = 0.0, peak_ref = 0.0;
	double            a60_full, a1k_full, a60_ref, a1k_ref;
	int               i;

	for (i = 0; i < frames; i++)
	{
		double s = 16000.0 * sin (2.0 * M_PI * 60.0 * i / 48000.0) +
		           16000.0 * sin (2.0 * M_PI * 1000.0 * i / 48000.0);
		stereo_pcm[i * 2] = (short)s;
		stereo_pcm[i * 2 + 1] = (short)s;
	}

	OpenLoopback (&lb, 1, "quakeray-neutral", 1);
	if (alIsExtensionPresent ("AL_SOFT_direct_channels_remix") == AL_TRUE)
	{
		s_full.direct_mode = AL_REMIX_UNMATCHED_SOFT;
		s_ref.direct_mode = AL_REMIX_UNMATCHED_SOFT;
	}
	RenderOneSource (&lb, &s_full, out_full);
	RenderOneSource (&lb, &s_ref, out_ref);
	CloseLoopback (&lb);

	for (i = win_start; i < win_start + win_len; i++)
	{
		double af = fabs ((double)out_full[i * 2]);
		double ar = fabs ((double)out_ref[i * 2]);
		if (af > peak_full)
			peak_full = af;
		if (ar > peak_ref)
			peak_ref = ar;
	}
	assert (peak_full < 0.6f && peak_ref > 0.05f);
	assert (fabs ((AmpToDb (peak_full) - AmpToDb (peak_ref)) - 12.0) < 0.2);

	a60_full = ComputeDftAmp (out_full, 0, win_start, win_len, 60.0, 48000);
	a1k_full = ComputeDftAmp (out_full, 0, win_start, win_len, 1000.0, 48000);
	a60_ref = ComputeDftAmp (out_ref, 0, win_start, win_len, 60.0, 48000);
	a1k_ref = ComputeDftAmp (out_ref, 0, win_start, win_len, 1000.0, 48000);
	assert (fabs ((AmpToDb (a60_full) - AmpToDb (a60_ref)) - 12.0) < 0.2);
	assert (fabs ((AmpToDb (a1k_full) - AmpToDb (a1k_ref)) - 12.0) < 0.2);
	assert (fabs ((AmpToDb (a60_full) - AmpToDb (a1k_full)) - (AmpToDb (a60_ref) - AmpToDb (a1k_ref))) < 0.1);

	Mem_Free (stereo_pcm);
	Mem_Free (out_full);
	Mem_Free (out_ref);
	puts ("Loopback: output limiter transparency on full-volume 1st-person shot passed");
}

static double ComputeRmsDb (const float *stereo, int channel, int start_frame, int num_frames)
{
	double sum = 0.0;
	int    n;

	for (n = 0; n < num_frames; n++)
	{
		double s = stereo[(start_frame + n) * 2 + channel];
		sum += s * s;
	}
	return AmpToDb (sqrt (sum / num_frames));
}

static void FillTaperedToneMono (short *pcm, int frames, double freq, double amp, int rate)
{
	int fade = rate / 200;
	int i;

	for (i = 0; i < frames; i++)
	{
		double w = 1.0;

		if (i < fade)
			w = 0.5 - 0.5 * cos (M_PI * i / fade);
		else if (i >= frames - fade)
			w = 0.5 - 0.5 * cos (M_PI * (frames - 1 - i) / fade);
		pcm[i] = (short)(amp * w * sin (2.0 * M_PI * freq * i / rate));
	}
}

static void RenderBurstWithEfx (loopback_ctx_t *lb, QrAudioEfx *efx, const reg_efx_spec_t *spec, float *out_stereo)
{
	ALuint buf = 0;
	ALuint src = 0;
	float  prime[256 * 2];
	float  flush[1024 * 2];

	qrAudioEfxReset (efx);
	qrAudioEfxUpdateRoom (efx, spec->probe, spec->cfg, 0.0f);
	/* Prime the active effect slot past DeviceClear so initial taps match live gameplay. */
	lb->render_samples (lb->device, prime, 256);

	alGenBuffers (1, &buf);
	alGenSources (1, &src);
	alBufferData (buf, spec->src.format, spec->src.pcm, spec->src.bytes, spec->src.rate);
	alSourcei (src, AL_BUFFER, (ALint)buf);
	alSourcei (src, AL_SOURCE_RELATIVE, spec->src.relative);
	alSource3f (src, AL_POSITION, spec->src.pos[0], spec->src.pos[1], spec->src.pos[2]);
	alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (src, AL_GAIN, spec->src.gain);
	if (spec->src.direct_mode != 0 && alIsExtensionPresent ("AL_SOFT_direct_channels") == AL_TRUE)
		alSourcei (src, AL_DIRECT_CHANNELS_SOFT, spec->src.direct_mode);
	qrAudioEfxConfigureSourceDefaults (efx, src);
	qrAudioEfxApplySource (efx, 0, src, spec->ac, spec->cfg);
	assert (alGetError () == AL_NO_ERROR);

	alSourcePlay (src);
	lb->render_samples (lb->device, out_stereo, spec->src.frames);

	alSourceStop (src);
	qrAudioEfxDetachSource (efx, src);
	alDeleteSources (1, &src);
	alDeleteBuffers (1, &buf);
	/* Flush residual reverb state before the next isolated test render. */
	if (efx->available && efx->alAuxiliaryEffectSloti)
		efx->alAuxiliaryEffectSloti (efx->aux_slot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);
	lb->render_samples (lb->device, flush, 1024);
}

static void TestEfxPreservesDryBassAndPunch (void)
{
	const int             burst_frames = 4800;
	const int             total_frames = 28800;
	short                *stereo_pcm = (short *)Mem_Alloc ((size_t)burst_frames * 2u * sizeof (short));
	short                *mono_pcm = (short *)Mem_Alloc ((size_t)burst_frames * sizeof (short));
	float                *out_off = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_subtle = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_indoor = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_sky = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_ui = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_3d_off = (float *)Mem_Alloc ((size_t)burst_frames * 2u * sizeof (float));
	float                *out_3d_open = (float *)Mem_Alloc ((size_t)burst_frames * 2u * sizeof (float));
	loopback_ctx_t        lb;
	QrAudioEfx            efx;
	ALint                 direct_mode = AL_TRUE;
	QrAudioRoomProbe      probe_indoor = {10.0f, 10.0f, 0.0f, 0, 1};
	QrAudioRoomProbe      probe_sky = {18.0f, 18.0f, 1.0f, 0, 1};
	QrAudioSourceAcoustic ac_fp = {0.0f, 0, 1, 0, 0, 0, 0, 0, 0, 0};
	QrAudioSourceAcoustic ac_ui = {0.0f, 0, 0, 1, 0, 0, 0, 0, 0, 0};
	QrAudioSourceAcoustic ac_world_open = {0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioEfxConfig      cfg_off = {QR_AUDIO_EFX_OFF, 0.35f, 1, 1};
	QrAudioEfxConfig      cfg_subtle = {QR_AUDIO_EFX_SUBTLE, 0.35f, 1, 1};
	QrAudioEfxConfig      cfg_on = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	QrAudioEfxConfig      cfg_dry3d = {QR_AUDIO_EFX_NORMAL, 0.0f, 1, 1};
	double                off_60, off_120, off_1k, sub_60, on_60, on_120, ui_60, ui_1k;
	double                atk_off_1k, atk_sub_1k, atk_on_1k;
	double                d3_off_60, d3_off_1k, d3_on_60, d3_on_1k;
	double                tail_subtle_db, tail_indoor_db, tail_sky_db, tail_ui_db;
	int                   i;

	for (i = 0; i < burst_frames; i++)
	{
		double s = 4000.0 * sin (2.0 * M_PI * 60.0 * i / 48000.0) +
		           4000.0 * sin (2.0 * M_PI * 120.0 * i / 48000.0) +
		           4000.0 * sin (2.0 * M_PI * 1000.0 * i / 48000.0);
		mono_pcm[i] = (short)s;
		stereo_pcm[i * 2] = (short)s;
		stereo_pcm[i * 2 + 1] = (short)s;
	}

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	if (alIsExtensionPresent ("AL_SOFT_direct_channels_remix") == AL_TRUE)
		direct_mode = AL_REMIX_UNMATCHED_SOFT;
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	{
		reg_source_spec_t src_fp = {AL_FORMAT_STEREO16, stereo_pcm, (ALsizei)(burst_frames * 4), 48000, {0, 0, 0}, AL_TRUE, 0.5f, direct_mode, -1, total_frames};
		reg_source_spec_t src_3d = {AL_FORMAT_MONO16, mono_pcm, (ALsizei)(burst_frames * 2), 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, burst_frames};
		reg_efx_spec_t    e_off = {src_fp, &probe_indoor, &ac_fp, &cfg_off};
		reg_efx_spec_t    e_sub = {src_fp, &probe_indoor, &ac_fp, &cfg_subtle};
		reg_efx_spec_t    e_ind = {src_fp, &probe_indoor, &ac_fp, &cfg_on};
		reg_efx_spec_t    e_sky = {src_fp, &probe_sky, &ac_fp, &cfg_on};
		reg_efx_spec_t    e_ui = {src_fp, &probe_indoor, &ac_ui, &cfg_on};
		reg_efx_spec_t    e_d3_off = {src_3d, &probe_indoor, &ac_world_open, &cfg_off};
		reg_efx_spec_t    e_d3_on = {src_3d, &probe_indoor, &ac_world_open, &cfg_dry3d};

		RenderBurstWithEfx (&lb, &efx, &e_off, out_off);
		RenderBurstWithEfx (&lb, &efx, &e_sub, out_subtle);
		RenderBurstWithEfx (&lb, &efx, &e_ind, out_indoor);
		RenderBurstWithEfx (&lb, &efx, &e_sky, out_sky);
		RenderBurstWithEfx (&lb, &efx, &e_ui, out_ui);
		RenderBurstWithEfx (&lb, &efx, &e_d3_off, out_3d_off);
		RenderBurstWithEfx (&lb, &efx, &e_d3_on, out_3d_open);
	}
	assert (alGetError () == AL_NO_ERROR);

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	off_60 = AmpToDb (ComputeDftAmp (out_off, 0, 1200, 2400, 60.0, 48000));
	off_120 = AmpToDb (ComputeDftAmp (out_off, 0, 1200, 2400, 120.0, 48000));
	off_1k = AmpToDb (ComputeDftAmp (out_off, 0, 1200, 2400, 1000.0, 48000));
	sub_60 = AmpToDb (ComputeDftAmp (out_subtle, 0, 1200, 2400, 60.0, 48000));
	on_60 = AmpToDb (ComputeDftAmp (out_indoor, 0, 1200, 2400, 60.0, 48000));
	on_120 = AmpToDb (ComputeDftAmp (out_indoor, 0, 1200, 2400, 120.0, 48000));
	atk_off_1k = AmpToDb (ComputeDftAmp (out_off, 0, 0, 960, 1000.0, 48000));
	atk_sub_1k = AmpToDb (ComputeDftAmp (out_subtle, 0, 0, 960, 1000.0, 48000));
	atk_on_1k = AmpToDb (ComputeDftAmp (out_indoor, 0, 0, 960, 1000.0, 48000));
	ui_60 = AmpToDb (ComputeDftAmp (out_ui, 0, 1200, 2400, 60.0, 48000));
	ui_1k = AmpToDb (ComputeDftAmp (out_ui, 0, 1200, 2400, 1000.0, 48000));
	d3_off_60 = AmpToDb (ComputeDftAmp (out_3d_off, 0, 1200, 2400, 60.0, 48000));
	d3_off_1k = AmpToDb (ComputeDftAmp (out_3d_off, 0, 1200, 2400, 1000.0, 48000));
	d3_on_60 = AmpToDb (ComputeDftAmp (out_3d_open, 0, 1200, 2400, 60.0, 48000));
	d3_on_1k = AmpToDb (ComputeDftAmp (out_3d_open, 0, 1200, 2400, 1000.0, 48000));

	tail_subtle_db = ComputeRmsDb (out_subtle, 0, 9600, 14400);
	tail_indoor_db = ComputeRmsDb (out_indoor, 0, 9600, 14400);
	tail_sky_db = ComputeRmsDb (out_sky, 0, 9600, 14400);
	tail_ui_db = ComputeRmsDb (out_ui, 0, 9600, 14400);

	assert (fabs (atk_sub_1k - atk_off_1k) < 0.05);
	assert (fabs (atk_on_1k - atk_off_1k) < 0.05);
	assert (sub_60 - off_60 >= -0.5);
	assert (sub_60 - off_60 <= 1.5);
	assert (on_60 - off_60 >= -0.5);
	assert (on_60 - off_60 <= 1.5);
	assert (on_120 - off_120 >= -0.5);
	assert (on_120 - off_120 <= 1.5);
	assert (fabs (d3_on_60 - d3_off_60) < 0.05);
	assert (fabs (d3_on_1k - d3_off_1k) < 0.05);

	assert (tail_subtle_db > off_1k - 28.0);
	assert (tail_subtle_db < off_1k - 12.0);
	assert (tail_indoor_db > off_1k - 20.0);
	assert (tail_indoor_db < off_1k - 8.5);
	assert (tail_indoor_db > tail_subtle_db + 3.0);
	assert (tail_sky_db < off_1k - 80.0);
	assert (tail_ui_db < off_1k - 80.0);
	assert (fabs (ui_60 - off_60) < 0.1);
	assert (fabs (ui_1k - off_1k) < 0.1);

	Mem_Free (stereo_pcm);
	Mem_Free (mono_pcm);
	Mem_Free (out_off);
	Mem_Free (out_subtle);
	Mem_Free (out_indoor);
	Mem_Free (out_sky);
	Mem_Free (out_ui);
	Mem_Free (out_3d_off);
	Mem_Free (out_3d_open);
	printf ("Loopback EFX: dry 1st-person bass/punch, subtle/normal weapon tail (%.1f/%.1f dB), outdoor dry sky and UI exclusion passed\n",
	        tail_subtle_db - off_1k, tail_indoor_db - off_1k);
}

static void TestEfxReverbTailAndLowCut (void)
{
	const int             burst_frames = 4800;
	const int             total_frames = 33600;
	short                *pcm_60 = (short *)Mem_Alloc ((size_t)burst_frames * sizeof (short));
	short                *pcm_1k = (short *)Mem_Alloc ((size_t)burst_frames * sizeof (short));
	float                *out_60 = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_1k = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_corr = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_big = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	loopback_ctx_t        lb;
	QrAudioEfx            efx;
	QrAudioRoomProbe      probe_hall = {10.0f, 10.0f, 0.0f, 0, 1};
	QrAudioRoomProbe      probe_corr = {2.5f, 2.5f, 0.0f, 0, 1};
	QrAudioRoomProbe      probe_big = {12.0f, 12.0f, 0.0f, 0, 1};
	QrAudioSourceAcoustic ac_world = {0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioEfxConfig      cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	double                dry_60, dry_1k, tail_60, tail_1k, tail_corr, late_corr_rel, late_big_rel;

	FillTaperedToneMono (pcm_60, burst_frames, 60.0, 12000.0, 48000);
	FillTaperedToneMono (pcm_1k, burst_frames, 1000.0, 12000.0, 48000);

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	{
		reg_source_spec_t src_60 = {AL_FORMAT_MONO16, pcm_60, (ALsizei)(burst_frames * 2), 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, total_frames};
		reg_source_spec_t src_1k = {AL_FORMAT_MONO16, pcm_1k, (ALsizei)(burst_frames * 2), 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, total_frames};
		reg_efx_spec_t    e_60 = {src_60, &probe_hall, &ac_world, &cfg};
		reg_efx_spec_t    e_1k = {src_1k, &probe_hall, &ac_world, &cfg};
		reg_efx_spec_t    e_corr = {src_1k, &probe_corr, &ac_world, &cfg};
		reg_efx_spec_t    e_big = {src_1k, &probe_big, &ac_world, &cfg};

		RenderBurstWithEfx (&lb, &efx, &e_60, out_60);
		RenderBurstWithEfx (&lb, &efx, &e_1k, out_1k);
		RenderBurstWithEfx (&lb, &efx, &e_corr, out_corr);
		RenderBurstWithEfx (&lb, &efx, &e_big, out_big);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	dry_60 = ComputeRmsDb (out_60, 0, 1200, 2400);
	dry_1k = ComputeRmsDb (out_1k, 0, 1200, 2400);
	tail_60 = ComputeRmsDb (out_60, 0, 9600, 16800) - dry_60;
	tail_1k = ComputeRmsDb (out_1k, 0, 9600, 16800) - dry_1k;

	assert (tail_1k > -30.0);
	assert (tail_60 <= tail_1k - 8.0);

	tail_corr = ComputeRmsDb (out_corr, 0, 9600, 16800) - ComputeRmsDb (out_corr, 0, 1200, 2400);
	late_corr_rel = ComputeRmsDb (out_corr, 0, 16800, 9600) - ComputeRmsDb (out_corr, 0, 1200, 2400);
	late_big_rel = ComputeRmsDb (out_big, 0, 16800, 9600) - ComputeRmsDb (out_big, 0, 1200, 2400);
	assert (tail_corr > -42.0);
	assert (late_big_rel > late_corr_rel + 4.0);

	Mem_Free (pcm_60);
	Mem_Free (pcm_1k);
	Mem_Free (out_60);
	Mem_Free (out_1k);
	Mem_Free (out_corr);
	Mem_Free (out_big);
	printf ("Loopback EFX: tail (1kHz %+.1f dB, 60Hz %+.1f dB, corridor %+.1f dB) and hall vs corridor (%+.1f vs %+.1f dB) passed\n",
	        tail_1k, tail_60, tail_corr, late_big_rel, late_corr_rel);
}

static void TestEfxMovingRoomNoTailChop (void)
{
	const int             burst_frames = 4800;
	const int             block_frames = 288;
	const int             num_blocks = 100;
	const int             total_frames = block_frames * num_blocks;
	short                *pcm_1k = (short *)Mem_Alloc ((size_t)burst_frames * sizeof (short));
	float                *out_stat = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_move = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	loopback_ctx_t        lb;
	QrAudioEfx            efx;
	QrAudioEfxConfig      cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	QrAudioSourceAcoustic ac_world = {0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	double                tail_stat, tail_move;
	int                   run, b;

	FillTaperedToneMono (pcm_1k, burst_frames, 1000.0, 12000.0, 48000);

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	for (run = 0; run < 2; run++)
	{
		ALuint           buf = 0, src = 0;
		float           *out = (run == 0) ? out_stat : out_move;
		QrAudioRoomProbe init_probe = {5.0f, 5.0f, 0.0f, 0, 1};
		float            flush[1024 * 2];

		qrAudioEfxReset (&efx);
		qrAudioEfxUpdateRoom (&efx, &init_probe, &cfg, 0.0f);

		alGenBuffers (1, &buf);
		alGenSources (1, &src);
		alBufferData (buf, AL_FORMAT_MONO16, pcm_1k, (ALsizei)(burst_frames * 2), 48000);
		alSourcei (src, AL_BUFFER, (ALint)buf);
		alSourcei (src, AL_SOURCE_RELATIVE, AL_TRUE);
		alSource3f (src, AL_POSITION, 0.0f, 0.0f, -4.0f);
		alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
		alSourcef (src, AL_GAIN, 0.5f);
		qrAudioEfxConfigureSourceDefaults (&efx, src);
		qrAudioEfxApplySource (&efx, 0, src, &ac_world, &cfg);
		alSourcePlay (src);

		for (b = 0; b < num_blocks; b++)
		{
			float            d = (run == 0) ? 5.0f : (5.0f + 0.15f * sinf ((float)b * 0.4f));
			QrAudioRoomProbe probe = {d, d, 0.0f, 0, 1};

			qrAudioEfxUpdateRoom (&efx, &probe, &cfg, 0.006f);
			lb.render_samples (lb.device, out + b * block_frames * 2, block_frames);
		}

		alSourceStop (src);
		qrAudioEfxDetachSource (&efx, src);
		alDeleteSources (1, &src);
		alDeleteBuffers (1, &buf);
		if (efx.available && efx.alAuxiliaryEffectSloti)
			efx.alAuxiliaryEffectSloti (efx.aux_slot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);
		lb.render_samples (lb.device, flush, 1024);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	tail_stat = ComputeRmsDb (out_stat, 0, 9600, 16800) - ComputeRmsDb (out_stat, 0, 1200, 2400);
	tail_move = ComputeRmsDb (out_move, 0, 9600, 16800) - ComputeRmsDb (out_move, 0, 1200, 2400);

	assert (tail_stat > -38.0);
	assert (fabs (tail_move - tail_stat) < 2.5);

	Mem_Free (pcm_1k);
	Mem_Free (out_stat);
	Mem_Free (out_move);
	printf ("Loopback EFX: moving room 165Hz stability (stationary %+.1f dB vs moving %+.1f dB) passed\n",
	        tail_stat, tail_move);
}

static void TestEfxOcclusionPreservesBass (void)
{
	const int             frames = 9600;
	const int             win_start = 2400;
	const int             win_len = 4800;
	short                *mono_pcm = (short *)Mem_Alloc ((size_t)frames * sizeof (short));
	float                *out_open = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float                *out_occ = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	float                *out_wat = (float *)Mem_Alloc ((size_t)frames * 2u * sizeof (float));
	loopback_ctx_t        lb;
	QrAudioEfx            efx;
	QrAudioRoomProbe      probe_air = {10.0f, 10.0f, 0.0f, 0, 1};
	QrAudioRoomProbe      probe_water = {10.0f, 10.0f, 0.0f, 1, 1};
	QrAudioSourceAcoustic ac_open = {0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioSourceAcoustic ac_occ = {1.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioEfxConfig      cfg = {QR_AUDIO_EFX_NORMAL, 0.0f, 1, 1};
	double                open_60, open_4k, occ_60, occ_4k, wat_60, wat_4k;
	int                   i;

	for (i = 0; i < frames; i++)
	{
		double s = 4000.0 * sin (2.0 * M_PI * 60.0 * i / 48000.0) +
		           4000.0 * sin (2.0 * M_PI * 120.0 * i / 48000.0) +
		           4000.0 * sin (2.0 * M_PI * 4000.0 * i / 48000.0);
		mono_pcm[i] = (short)s;
	}

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	{
		reg_source_spec_t src = {AL_FORMAT_MONO16, mono_pcm, (ALsizei)(frames * 2), 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, frames};
		reg_efx_spec_t    e_open = {src, &probe_air, &ac_open, &cfg};
		reg_efx_spec_t    e_occ = {src, &probe_air, &ac_occ, &cfg};
		reg_efx_spec_t    e_wat = {src, &probe_water, &ac_open, &cfg};

		RenderBurstWithEfx (&lb, &efx, &e_open, out_open);
		RenderBurstWithEfx (&lb, &efx, &e_occ, out_occ);
		RenderBurstWithEfx (&lb, &efx, &e_wat, out_wat);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	open_60 = AmpToDb (ComputeDftAmp (out_open, 0, win_start, win_len, 60.0, 48000));
	open_4k = AmpToDb (ComputeDftAmp (out_open, 0, win_start, win_len, 4000.0, 48000));
	occ_60 = AmpToDb (ComputeDftAmp (out_occ, 0, win_start, win_len, 60.0, 48000));
	occ_4k = AmpToDb (ComputeDftAmp (out_occ, 0, win_start, win_len, 4000.0, 48000));
	wat_60 = AmpToDb (ComputeDftAmp (out_wat, 0, win_start, win_len, 60.0, 48000));
	wat_4k = AmpToDb (ComputeDftAmp (out_wat, 0, win_start, win_len, 4000.0, 48000));

	assert (open_4k - occ_4k >= 8.0);
	assert ((open_4k - occ_4k) - (open_60 - occ_60) >= 5.0);
	assert (open_60 - occ_60 <= 9.0);
	assert (open_4k - wat_4k >= 10.0);
	assert (open_60 - wat_60 <= 3.0);

	Mem_Free (mono_pcm);
	Mem_Free (out_open);
	Mem_Free (out_occ);
	Mem_Free (out_wat);
	printf ("Loopback EFX: occlusion (-%.1f dB HF vs -%.1f dB 60Hz) and underwater (-%.1f dB HF vs -%.1f dB 60Hz) passed\n",
	        open_4k - occ_4k, open_60 - occ_60, open_4k - wat_4k, open_60 - wat_60);
}

static void RegRenderSmoothSequence (loopback_ctx_t *lb, QrAudioEfx *efx, const QrAudioEfxConfig *cfg,
                                     const short *pcm, float *out, float *out_wet_in, float *out_wet_sky)
{
	const int block_frames = 480;
	const int num_blocks = 110;
	ALuint    buf = 0;
	ALuint    src = 0;
	int       b;

	alGenBuffers (1, &buf);
	alGenSources (1, &src);
	alBufferData (buf, AL_FORMAT_MONO16, pcm, 48000 * 2, 48000);
	alSourcei (src, AL_BUFFER, (ALint)buf);
	alSourcei (src, AL_LOOPING, AL_TRUE);
	alSourcei (src, AL_SOURCE_RELATIVE, AL_TRUE);
	alSource3f (src, AL_POSITION, 0.0f, 0.0f, -4.0f);
	alSourcef (src, AL_ROLLOFF_FACTOR, 0.0f);
	alSourcef (src, AL_GAIN, 0.5f);
	qrAudioEfxConfigureSourceDefaults (efx, src);
	alSourcePlay (src);

	for (b = 0; b < num_blocks; b++)
	{
		int                   in_water = (b >= 30 && b < 60) ? 1 : 0;
		int                   in_sky = (b >= 60) ? 1 : 0;
		QrAudioRoomProbe      probe = {in_sky ? 18.0f : 10.0f, in_sky ? 18.0f : 10.0f, in_sky ? 1.0f : 0.0f, in_water, 1};
		QrAudioSourceAcoustic ac = {in_water ? 1.0f : 0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};

		qrAudioEfxUpdateRoom (efx, &probe, cfg, 0.01f);
		qrAudioEfxApplySource (efx, 0, src, &ac, cfg);
		if (b == 29)
			*out_wet_in = efx->wet_gain;
		if (b == num_blocks - 1)
			*out_wet_sky = efx->wet_gain;
		lb->render_samples (lb->device, out + b * block_frames * 2, block_frames);
	}

	alSourceStop (src);
	qrAudioEfxDetachSource (efx, src);
	alDeleteSources (1, &src);
	alDeleteBuffers (1, &buf);
}

static double RegComputeMaxJump (const float *out, int total_frames)
{
	double max_jump = 0.0;
	int    i;

	for (i = 0; i < total_frames * 2; i++)
		assert (isfinite (out[i]) && fabsf (out[i]) < 1.0f);
	for (i = 481; i < total_frames; i++)
	{
		double dl = fabs ((double)out[i * 2] - (double)out[(i - 1) * 2]);
		double dr = fabs ((double)out[i * 2 + 1] - (double)out[(i - 1) * 2 + 1]);
		if (dl > max_jump)
			max_jump = dl;
		if (dr > max_jump)
			max_jump = dr;
	}
	return max_jump;
}

static void TestEfxSmoothTransitions (void)
{
	const int        total_frames = 480 * 110;
	short           *mono_pcm = (short *)Mem_Alloc ((size_t)48000 * sizeof (short));
	float           *out = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	loopback_ctx_t   lb;
	QrAudioEfx       efx;
	QrAudioEfxConfig cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	double           max_jump;
	float            wet_indoor = 0.0f;
	float            wet_sky = 0.0f;
	int              i;

	for (i = 0; i < 48000; i++)
		mono_pcm[i] = (short)(4000.0 * sin (2.0 * M_PI * 440.0 * i / 48000.0));

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);
	RegRenderSmoothSequence (&lb, &efx, &cfg, mono_pcm, out, &wet_indoor, &wet_sky);
	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	max_jump = RegComputeMaxJump (out, total_frames);
	assert (max_jump < 0.15);
	assert (wet_indoor > 0.50f && wet_sky < wet_indoor * 0.50f);

	Mem_Free (mono_pcm);
	Mem_Free (out);
	printf ("Loopback EFX: smooth transitions (max delta %.4f, wet %.2f -> %.2f) passed\n", max_jump, wet_indoor, wet_sky);
}

static void RegBuildCourtyardProbe (int mode, QrAudioRoomProbe *out)
{
	static const int sky_masks[4][QR_AUDIO_PROBE_RAYS] = {
		{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1},
		{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0},
		{0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0},
	};
	float dists[QR_AUDIO_PROBE_RAYS];
	int   is_sky[QR_AUDIO_PROBE_RAYS];
	int   i;

	for (i = 0; i < QR_AUDIO_PROBE_RAYS; i++)
	{
		float base = (i < 4) ? 12.0f : 10.0f;

		if (mode == 0)
			base = 12.0f;
		else if (mode == 3 && i == 8)
			base = 6.0f;
		is_sky[i] = sky_masks[mode][i];
		dists[i] = is_sky[i] ? 24.0f : base;
	}
	SNDAC_CombineRoomHits (dists, is_sky, QR_AUDIO_PROBE_RAYS, out);
}

static void TestEfxOpenSkyCourtyardNoHallEcho (void)
{
	const int             burst_frames = 4800;
	const int             total_frames = 28800;
	short                *pcm_1k = (short *)Mem_Alloc ((size_t)burst_frames * sizeof (short));
	float                *out_closed = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_court = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_edge = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float                *out_door = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	QrAudioRoomProbe      probe_closed, probe_court, probe_edge, probe_door;
	QrAudioSourceAcoustic ac_world = {0.0f, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	QrAudioEfxConfig      cfg = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	loopback_ctx_t        lb;
	QrAudioEfx            efx;
	double                tail_closed, tail_court, tail_edge, tail_door;

	RegBuildCourtyardProbe (0, &probe_closed);
	RegBuildCourtyardProbe (1, &probe_court);
	RegBuildCourtyardProbe (2, &probe_edge);
	RegBuildCourtyardProbe (3, &probe_door);
	assert (probe_closed.sky_fraction == 0.0f && fabsf (probe_closed.mean_dist_m - 12.0f) < 0.01f);
	assert (probe_court.sky_fraction >= 0.85f && probe_court.mean_dist_m <= 12.1f);

	FillTaperedToneMono (pcm_1k, burst_frames, 1000.0, 12000.0, 48000);
	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	{
		reg_source_spec_t src = {AL_FORMAT_MONO16, pcm_1k, (ALsizei)(burst_frames * 2), 48000, {0, 0, -4.0f}, AL_TRUE, 0.5f, 0, -1, total_frames};
		reg_efx_spec_t    e_closed = {src, &probe_closed, &ac_world, &cfg};
		reg_efx_spec_t    e_court = {src, &probe_court, &ac_world, &cfg};
		reg_efx_spec_t    e_edge = {src, &probe_edge, &ac_world, &cfg};
		reg_efx_spec_t    e_door = {src, &probe_door, &ac_world, &cfg};

		RenderBurstWithEfx (&lb, &efx, &e_closed, out_closed);
		RenderBurstWithEfx (&lb, &efx, &e_court, out_court);
		RenderBurstWithEfx (&lb, &efx, &e_edge, out_edge);
		RenderBurstWithEfx (&lb, &efx, &e_door, out_door);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	tail_closed = ComputeRmsDb (out_closed, 0, 9600, 14400) - ComputeRmsDb (out_closed, 0, 288, 672);
	tail_court = ComputeRmsDb (out_court, 0, 9600, 14400) - ComputeRmsDb (out_court, 0, 288, 672);
	tail_edge = ComputeRmsDb (out_edge, 0, 9600, 14400) - ComputeRmsDb (out_edge, 0, 288, 672);
	tail_door = ComputeRmsDb (out_door, 0, 9600, 14400) - ComputeRmsDb (out_door, 0, 288, 672);

	assert (tail_court < -80.0);
	assert (tail_edge <= tail_closed - 18.0);
	assert (tail_door >= tail_closed - 12.0);
	assert (tail_door >= tail_edge + 20.0);

	Mem_Free (pcm_1k);
	Mem_Free (out_closed);
	Mem_Free (out_court);
	Mem_Free (out_edge);
	Mem_Free (out_door);
	printf ("Loopback EFX: courtyard open sky (closed %+.1f dB, doorway %+.1f dB, edge %+.1f dB, sky %+.1f dB) passed\n",
	        tail_closed, tail_door, tail_edge, tail_court);
}

static void RenderClassifiedBurst (loopback_ctx_t *lb, QrAudioEfx *efx, const reg_class_spec_t *spec, float *out_stereo)
{
	sndac_sound_class_t   sound_class = SNDAC_ClassifySound (spec->sfx_name);
	float                 atten_scale = SNDAC_AttenuationScale (sound_class);
	float                 gain_boost = SNDAC_GainBoost (sound_class);
	float                 rev_weight = SNDAC_ReverbWeight (sound_class);
	float                 dist_norm = (spec->dist_m * 32.0f) * atten_scale / 1000.0f;
	float                 dry_atten = SNDAC_DistanceAttenuation (dist_norm);
	float                 base_gain = (255.0f / 510.0f) * 0.7f * gain_boost;
	QrAudioSourceAcoustic ac = {0};
	float                 source_gain;

	ac.occlusion = spec->occlusion;
	ac.dry_atten = dry_atten;
	ac.reverb_weight = rev_weight;
	ac.is_explosive = (sound_class == SNDAC_CLASS_EXPLOSION) ? 1 : 0;

	qrAudioEfxReset (efx);
	qrAudioEfxUpdateRoom (efx, spec->probe, spec->cfg, 0.0f);
	source_gain = qrAudioEfxComputeSourceGain (efx, &ac, spec->cfg, base_gain, &ac.dry_scale, &ac.wet_scale);
	{
		reg_source_spec_t src = {AL_FORMAT_MONO16, spec->pcm, (ALsizei)(spec->burst_frames * 2), 48000, {0, 0, -4.0f}, AL_TRUE, source_gain, 0, -1, spec->total_frames};
		reg_efx_spec_t    efx_spec = {src, spec->probe, &ac, spec->cfg};

		RenderBurstWithEfx (lb, efx, &efx_spec, out_stereo);
	}
}

static void RegAssertClassificationAndCurve (void)
{
	float prev_att = 1.0f;
	int   step;

	assert (SNDAC_ClassifySound ("weapons/r_exp3.wav") == SNDAC_CLASS_EXPLOSION);
	assert (SNDAC_ClassifySound ("shambler/sboom.wav") == SNDAC_CLASS_EXPLOSION);
	assert (SNDAC_ClassifySound ("ambience/thunder1.wav") == SNDAC_CLASS_EXPLOSION);
	assert (SNDAC_ClassifySound ("weapons/sgun1.wav") == SNDAC_CLASS_HEAVY_WEAPON);
	assert (SNDAC_ClassifySound ("weapons/grenade.wav") == SNDAC_CLASS_HEAVY_WEAPON);
	assert (SNDAC_ClassifySound ("weapons/shotgn2.wav") == SNDAC_CLASS_HEAVY_WEAPON);
	assert (SNDAC_ClassifySound ("soldier/sattck1.wav") == SNDAC_CLASS_HEAVY_WEAPON);
	assert (SNDAC_ClassifySound ("ogre/ogwake.wav") == SNDAC_CLASS_DEFAULT);
	assert (SNDAC_ClassifySound ("weapons/pkup.wav") == SNDAC_CLASS_DEFAULT);
	assert (SNDAC_ClassifySound ("weapons/ric1.wav") == SNDAC_CLASS_DEFAULT);
	assert (SNDAC_ClassifySound ("nav_editor/add_node.wav") == SNDAC_CLASS_DEFAULT);
	assert (SNDAC_DistanceAttenuation (0.0f) == 1.0f);
	assert (SNDAC_DistanceAttenuation (1.0f) > 0.05f);
	assert (SNDAC_DistanceAttenuation (1.5f) > 0.015f);
	assert (SNDAC_DistanceAttenuation (2.5f) == 0.0f);
	for (step = 1; step <= 45; step++)
	{
		float x = 0.05f * (float)step;
		float cur_att = SNDAC_DistanceAttenuation (x);
		assert (cur_att <= prev_att && (prev_att - cur_att) < 0.15f);
		prev_att = cur_att;
	}
	assert (fabsf (SNDAC_GainBoost (SNDAC_CLASS_EXPLOSION) - 1.45f) < 0.01f);
}

static void TestEfxExplosionVsMonsterDistance (void)
{
	const int        burst_frames = 4800;
	const int        total_frames = 28800;
	const int        occ_frames = 9600;
	short           *pcm_1k = (short *)Mem_Alloc ((size_t)burst_frames * sizeof (short));
	short           *pcm_dual = (short *)Mem_Alloc ((size_t)occ_frames * sizeof (short));
	float           *out_mon_hall = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float           *out_exp_hall = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float           *out_exp_sky = (float *)Mem_Alloc ((size_t)total_frames * 2u * sizeof (float));
	float           *out_norm_open = (float *)Mem_Alloc ((size_t)occ_frames * 2u * sizeof (float));
	float           *out_norm_occ = (float *)Mem_Alloc ((size_t)occ_frames * 2u * sizeof (float));
	float           *out_exp_open = (float *)Mem_Alloc ((size_t)occ_frames * 2u * sizeof (float));
	float           *out_exp_occ = (float *)Mem_Alloc ((size_t)occ_frames * 2u * sizeof (float));
	QrAudioRoomProbe probe_hall = {10.0f, 10.0f, 0.0f, 0, 1};
	QrAudioRoomProbe probe_sky = {12.0f, 12.0f, 0.90f, 0, 1};
	QrAudioEfxConfig cfg_norm = {QR_AUDIO_EFX_NORMAL, 0.35f, 1, 1};
	QrAudioEfxConfig cfg_dry = {QR_AUDIO_EFX_NORMAL, 0.0f, 1, 1};
	loopback_ctx_t   lb;
	QrAudioEfx       efx;
	double           mon_dry, mon_tail, exp_dry, exp_tail, sky_dry, sky_tail;
	double           norm_open_60, norm_occ_60, exp_open_60, exp_occ_60, exp_open_4k, exp_occ_4k;
	double           norm_bass_ret, exp_bass_ret;
	int              i;

	RegAssertClassificationAndCurve ();

	FillTaperedToneMono (pcm_1k, burst_frames, 1000.0, 12000.0, 48000);
	for (i = 0; i < occ_frames; i++)
		pcm_dual[i] = (short)(4000.0 * sin (2.0 * M_PI * 60.0 * i / 48000.0) +
		                      4000.0 * sin (2.0 * M_PI * 4000.0 * i / 48000.0));

	OpenLoopback (&lb, 1, "quakeray-neutral", 0);
	assert (qrAudioEfxInit (&efx, lb.device, 8) == 1);

	{
		reg_class_spec_t c_mon = {"ogre/ogwake.wav", 30.0f, 0.0f, &probe_hall, &cfg_norm, pcm_1k, burst_frames, total_frames};
		reg_class_spec_t c_exp = {"weapons/r_exp3.wav", 30.0f, 0.0f, &probe_hall, &cfg_norm, pcm_1k, burst_frames, total_frames};
		reg_class_spec_t c_sky = {"weapons/r_exp3.wav", 30.0f, 0.0f, &probe_sky, &cfg_norm, pcm_1k, burst_frames, total_frames};
		reg_class_spec_t c_no = {"ogre/ogwake.wav", 10.0f, 0.0f, &probe_hall, &cfg_dry, pcm_dual, occ_frames, occ_frames};
		reg_class_spec_t c_nc = {"ogre/ogwake.wav", 10.0f, 1.0f, &probe_hall, &cfg_dry, pcm_dual, occ_frames, occ_frames};
		reg_class_spec_t c_eo = {"weapons/r_exp3.wav", 10.0f, 0.0f, &probe_hall, &cfg_dry, pcm_dual, occ_frames, occ_frames};
		reg_class_spec_t c_ec = {"weapons/r_exp3.wav", 10.0f, 1.0f, &probe_hall, &cfg_dry, pcm_dual, occ_frames, occ_frames};

		RenderClassifiedBurst (&lb, &efx, &c_mon, out_mon_hall);
		RenderClassifiedBurst (&lb, &efx, &c_exp, out_exp_hall);
		RenderClassifiedBurst (&lb, &efx, &c_sky, out_exp_sky);
		RenderClassifiedBurst (&lb, &efx, &c_no, out_norm_open);
		RenderClassifiedBurst (&lb, &efx, &c_nc, out_norm_occ);
		RenderClassifiedBurst (&lb, &efx, &c_eo, out_exp_open);
		RenderClassifiedBurst (&lb, &efx, &c_ec, out_exp_occ);
	}

	qrAudioEfxShutdown (&efx);
	CloseLoopback (&lb);

	mon_dry = ComputeRmsDb (out_mon_hall, 0, 288, 672);
	mon_tail = ComputeRmsDb (out_mon_hall, 0, 9600, 14400);
	exp_dry = ComputeRmsDb (out_exp_hall, 0, 288, 672);
	exp_tail = ComputeRmsDb (out_exp_hall, 0, 9600, 14400);
	sky_dry = ComputeRmsDb (out_exp_sky, 0, 288, 672);
	sky_tail = ComputeRmsDb (out_exp_sky, 0, 9600, 14400);

	assert (exp_dry >= mon_dry + 14.0 && exp_tail >= mon_tail + 11.0);
	assert (exp_tail > exp_dry - 12.0 && mon_tail > mon_dry - 10.0);
	assert (fabs (sky_dry - exp_dry) < 1.5 && sky_tail < sky_dry - 80.0);

	norm_open_60 = AmpToDb (ComputeDftAmp (out_norm_open, 0, 2400, 4800, 60.0, 48000));
	norm_occ_60 = AmpToDb (ComputeDftAmp (out_norm_occ, 0, 2400, 4800, 60.0, 48000));
	exp_open_60 = AmpToDb (ComputeDftAmp (out_exp_open, 0, 2400, 4800, 60.0, 48000));
	exp_occ_60 = AmpToDb (ComputeDftAmp (out_exp_occ, 0, 2400, 4800, 60.0, 48000));
	exp_open_4k = AmpToDb (ComputeDftAmp (out_exp_open, 0, 2400, 4800, 4000.0, 48000));
	exp_occ_4k = AmpToDb (ComputeDftAmp (out_exp_occ, 0, 2400, 4800, 4000.0, 48000));
	norm_bass_ret = norm_occ_60 - norm_open_60;
	exp_bass_ret = exp_occ_60 - exp_open_60;

	assert (exp_bass_ret >= norm_bass_ret + 3.5);
	assert (exp_open_4k - exp_occ_4k >= 10.0);

	Mem_Free (pcm_1k);
	Mem_Free (pcm_dual);
	Mem_Free (out_mon_hall);
	Mem_Free (out_exp_hall);
	Mem_Free (out_exp_sky);
	Mem_Free (out_norm_open);
	Mem_Free (out_norm_occ);
	Mem_Free (out_exp_open);
	Mem_Free (out_exp_occ);
	printf ("Loopback EFX: 30m distance explosion vs monster (dry %.1f vs %.1f dB, tail %.1f vs %.1f dB, wall 60Hz %+.1f vs %+.1f dB) passed\n",
	        exp_dry, mon_dry, exp_tail, mon_tail, exp_bass_ret, norm_bass_ret);
}

static void TestMixGainScaleTokens (void)
{
	assert (fabsf (SNDAC_MixGainScale ("weapons/r_exp3.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("shambler/sboom.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("ambience/thunder1.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("ad/explode1.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("weapons/pkup.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("weapons/lock4.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("sound/weapons/pkup.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("sound/weapons/lock4.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/ammo_shells.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/pack.wav") - 0.75f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/backpack.wav") - 0.75f) < 1e-5f);

	assert (fabsf (SNDAC_MixGainScale ("ogre/ogwake.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("weapons/sgun1.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("weapons/shotgn2.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("weapons/ric1.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/health1.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/armor1.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/r_item1.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("items/damage.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("misc/menu1.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("nav_editor/add_node.wav") - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale (NULL) - 1.0f) < 1e-5f);
	assert (fabsf (SNDAC_MixGainScale ("") - 1.0f) < 1e-5f);
}

static void TestChannelBaseGainMixScales (float ref_gain)
{
	sfx_t      sfx_exp = {0};
	sfx_t      sfx_pkup = {0};
	sfx_t      sfx_ammo = {0};
	sfx_t      sfx_health = {0};
	sfx_t      sfx_shot = {0};
	channel_t  zero_ch = {0};
	channel_t *ch = &snd_channels[NUM_AMBIENTS];

	q_strlcpy (sfx_exp.name, "weapons/r_exp3.wav", sizeof (sfx_exp.name));
	q_strlcpy (sfx_pkup.name, "weapons/pkup.wav", sizeof (sfx_pkup.name));
	q_strlcpy (sfx_ammo.name, "weapons/lock4.wav", sizeof (sfx_ammo.name));
	q_strlcpy (sfx_health.name, "items/health1.wav", sizeof (sfx_health.name));
	q_strlcpy (sfx_shot.name, "weapons/sgun1.wav", sizeof (sfx_shot.name));

	*ch = zero_ch;
	ch->master_vol = 255;
	ch->entnum = 2;
	ch->sfx = &sfx_exp;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain * 1.45f * 0.75f) < 1e-4f);

	ch->entnum = 1;
	ch->sfx = &sfx_pkup;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain * 0.75f) < 1e-4f);

	ch->sfx = &sfx_ammo;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain * 0.75f) < 1e-4f);

	ch->entnum = 2;
	ch->sfx = &sfx_ammo;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain * 0.75f) < 1e-4f);

	ch->entnum = 1;
	ch->sfx = &sfx_health;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain) < 1e-4f);

	ch->sfx = &sfx_shot;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain) < 1e-4f);

	ch->sfx = &sfx_pkup;
	ch->is_ui = true;
	assert (fabsf (SNDAL_ChannelBaseGain (ch) - ref_gain) < 1e-4f);
	*ch = zero_ch;
}

static int StartMixTestChannel (int idx, sfx_t *sfx, int entnum, float x_ofs, float dist_mult)
{
	channel_t  zero_ch = {0};
	channel_t *ch = &snd_channels[idx];
	int        slot;

	*ch = zero_ch;
	ch->sfx = sfx;
	ch->entnum = entnum;
	ch->origin[0] = listener_origin[0] + x_ofs;
	ch->origin[1] = listener_origin[1];
	ch->origin[2] = listener_origin[2];
	ch->dist_mult = dist_mult;
	ch->end = 48000;
	ch->master_vol = 255;
	SNDAL_StartChannel (ch);
	slot = sndal_binding[idx];
	assert (slot >= 0);
	return slot;
}

static void TestMixBalanceEfxAlGain (float ref_gain)
{
	sfx_t                 sfx_exp = {0};
	sfx_t                 sfx_pkup = {0};
	sfx_t                 sfx_ammo = {0};
	sfx_t                 sfx_health = {0};
	channel_t             zero_ch = {0};
	QrAudioSourceAcoustic ac = {0};
	QrAudioEfxConfig      cfg = {0};
	ALfloat               pkup_gain = 0.0f;
	ALfloat               ammo_gain = 0.0f;
	ALfloat               health_gain = 0.0f;
	ALfloat               exp_gain = 0.0f;
	float                 unscaled_exp_gain;
	int                   slot_pkup, slot_ammo, slot_health, slot_exp;
	qboolean              ok;

	q_strlcpy (sfx_exp.name, "weapons/r_exp3.wav", sizeof (sfx_exp.name));
	q_strlcpy (sfx_pkup.name, "weapons/pkup.wav", sizeof (sfx_pkup.name));
	q_strlcpy (sfx_ammo.name, "weapons/lock4.wav", sizeof (sfx_ammo.name));
	q_strlcpy (sfx_health.name, "items/health1.wav", sizeof (sfx_health.name));

	s_openal_hrtf.value = 1.0f;
	s_openal_hrtf_profile.string = "neutral";
	s_efx.value = 2.0f;
	ok = SNDAL_Init ();
	assert (ok);
	assert (SNDAL_HrtfEnabled ());
	assert (sndal_efx.available);
	SNDAL_Update ();
	assert (sndal_efx.active);

	sfx_pkup.cache = AllocTestSfxCache (48000, 48000, 2);
	sfx_ammo.cache = AllocTestSfxCache (48000, 48000, 2);
	sfx_health.cache = AllocTestSfxCache (48000, 48000, 2);
	sfx_exp.cache = AllocTestSfxCache (48000, 48000, 2);

	slot_pkup = StartMixTestChannel (NUM_AMBIENTS, &sfx_pkup, 1, 0.0f, 0.0f);
	slot_ammo = StartMixTestChannel (NUM_AMBIENTS + 1, &sfx_ammo, 1, 0.0f, 0.0f);
	slot_health = StartMixTestChannel (NUM_AMBIENTS + 2, &sfx_health, 1, 0.0f, 0.0f);
	slot_exp = StartMixTestChannel (NUM_AMBIENTS + 3, &sfx_exp, 2, 64.0f, 0.30f / 1000.0f);

	alGetSourcef (sndal_sources[slot_pkup].source, AL_GAIN, &pkup_gain);
	alGetSourcef (sndal_sources[slot_ammo].source, AL_GAIN, &ammo_gain);
	alGetSourcef (sndal_sources[slot_health].source, AL_GAIN, &health_gain);
	alGetSourcef (sndal_sources[slot_exp].source, AL_GAIN, &exp_gain);

	assert (fabsf (pkup_gain - health_gain * 0.75f) < 1e-3f);
	assert (fabsf (ammo_gain - health_gain * 0.75f) < 1e-3f);

	ac.dry_atten = SNDAC_DistanceAttenuation (64.0f * (0.30f / 1000.0f));
	ac.reverb_weight = SNDAC_ReverbWeight (SNDAC_CLASS_EXPLOSION);
	ac.is_explosive = 1;
	SNDAL_GetEfxConfig (&cfg);
	unscaled_exp_gain = qrAudioEfxComputeSourceGain (&sndal_efx, &ac, &cfg,
	                                                 ref_gain * SNDAC_GainBoost (SNDAC_CLASS_EXPLOSION),
	                                                 NULL, NULL);
	assert (fabsf (exp_gain - unscaled_exp_gain * 0.75f) < 1e-3f);

	SNDAL_StopAll ();
	SNDAL_Shutdown ();
	Mem_Free (sfx_pkup.cache);
	Mem_Free (sfx_ammo.cache);
	Mem_Free (sfx_health.cache);
	Mem_Free (sfx_exp.cache);
	snd_channels[NUM_AMBIENTS] = zero_ch;
	snd_channels[NUM_AMBIENTS + 1] = zero_ch;
	snd_channels[NUM_AMBIENTS + 2] = zero_ch;
	snd_channels[NUM_AMBIENTS + 3] = zero_ch;
}

static void TestSpatialMixBalanceScales (void)
{
	const int   saved_viewentity = cl.viewentity;
	const float saved_sfxvolume = sfxvolume.value;
	const float saved_efx = s_efx.value;
	const float saved_hrtf = s_openal_hrtf.value;
	const char *saved_profile = s_openal_hrtf_profile.string;
	const int   saved_paintedtime = paintedtime;
	const float ref_gain = (255.0f / 510.0f) * 0.7f;
	channel_t   zero_ch = {0};
	int         i;

	TestMixGainScaleTokens ();

	cl.viewentity = 1;
	sfxvolume.value = 0.7f;
	for (i = 0; i < MAX_CHANNELS; i++)
		snd_channels[i] = zero_ch;
	paintedtime = 0;

	TestChannelBaseGainMixScales (ref_gain);
	TestMixBalanceEfxAlGain (ref_gain);

	for (i = 0; i < MAX_CHANNELS; i++)
		snd_channels[i] = zero_ch;
	cl.viewentity = saved_viewentity;
	sfxvolume.value = saved_sfxvolume;
	s_efx.value = saved_efx;
	s_openal_hrtf.value = saved_hrtf;
	s_openal_hrtf_profile.string = saved_profile;
	paintedtime = saved_paintedtime;
	puts ("Spatial mix balance: -25% explosion and weapon/ammo pickup scaling (direct + EFX) passed");
}

static void TestWaveHeaders (void)
{
	byte wav[48] = {
		'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E',
		'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
		0x11, 0x2b, 0, 0, 0x11, 0x2b, 0, 0, 1, 0, 8, 0,
		'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 128, 255, 128
	};
	wavinfo_t info;
	int       size;

	info = GetWavinfo ("test", wav, sizeof (wav));
	assert (info.samples == 4 && info.rate == 11025 && info.loopstart == -1 && info.dataofs == 44);
	for (size = 0; size < (int)sizeof (wav); size++)
	{
		info = GetWavinfo ("truncated", wav, size);
		assert (info.samples == 0);
	}
	wav[16] = 2;
	info = GetWavinfo ("short fmt", wav, sizeof (wav));
	assert (info.samples == 0);
	puts ("WAV: valid PCM, every truncation boundary and short format chunk passed");
}

int main (void)
{
#if defined(_WIN32) && defined(_MSC_VER)
	_set_abort_behavior (0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
	_CrtSetReportMode (_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile (_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
#endif
	TestResampling ();
	TestWaveHeaders ();
	TestBackend ();
	TestFirstPersonDirectBypass ();
	TestNeutralHrtfBassAndSpatial ();
	TestNativeRateAntiAliasing ();
	TestTimingAcrossSampleRates ();
	TestLimiterTransparency ();
	TestEfxPreservesDryBassAndPunch ();
	TestEfxReverbTailAndLowCut ();
	TestEfxMovingRoomNoTailChop ();
	TestEfxOcclusionPreservesBass ();
	TestEfxSmoothTransitions ();
	TestEfxOpenSkyCourtyardNoHallEcho ();
	TestEfxExplosionVsMonsterDistance ();
	TestSpatialMixBalanceScales ();
	return 0;
}
