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

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <qray/effects_policy.h>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(condition, ...)                          \
	do                                                 \
	{                                                  \
		g_checks++;                                    \
		if (!(condition))                              \
		{                                              \
			g_failures++;                              \
			printf ("FAIL: ");                         \
			printf (__VA_ARGS__);                      \
			printf ("\n");                             \
		}                                              \
	} while (0)

typedef struct
{
	const char *name;
	float       value;
	float       maximum;
	float       enable_val;
	float       expected_percent;
} slider_default_case_t;

typedef struct
{
	const char *name;
	const char *str;
	float       value;
} default_str_case_t;

static void Test_EffectsSliderDefaults (void)
{
	const slider_default_case_t cases[] = {
		{"Bloom", QR_DEFAULT_BLOOM_INTENSITY, QR_SLIDER_MAX_BLOOM_INTENSITY, QR_DEFAULT_BLOOM, 100.0f},
		{"Near DOF", QR_DEFAULT_DOF_NEAR, QR_SLIDER_MAX_DOF_NEAR, 1.0f, 100.0f},
		{"Tonemap power", QR_DEFAULT_TONEMAP_POWER, QR_SLIDER_MAX_TONEMAP_POWER, 1.0f, 100.0f},
		{"Damage aberration", QR_DEFAULT_EF_DAMAGE_STRENGTH, QR_SLIDER_MAX_EF_DAMAGE_STRENGTH, QR_DEFAULT_EF_DAMAGE, 100.0f},
		{"Liquid aberration", QR_DEFAULT_EF_LIQUID_STRENGTH, QR_SLIDER_MAX_EF_LIQUID_STRENGTH, QR_DEFAULT_EF_LIQUID, 100.0f},
		{"Sharpen", QR_DEFAULT_SHARPEN_STRENGTH, QR_SLIDER_MAX_SHARPEN_STRENGTH, QR_DEFAULT_SHARPEN, 100.0f},
		{"Vignette", QR_DEFAULT_VIGNETTE, QR_SLIDER_MAX_VIGNETTE, 1.0f, 100.0f},
		{"Film grain", QR_DEFAULT_FILMGRAIN, QR_SLIDER_MAX_FILMGRAIN, 1.0f, 50.0f},
		{"Local exposure", QR_DEFAULT_LOCAL_EXPOSURE, QR_SLIDER_MAX_LOCAL_EXPOSURE, 1.0f, 0.0f},
		{"Sun lens flare", QR_DEFAULT_LENS_FLARE_INTENSITY, QR_SLIDER_MAX_LENS_FLARE_INTENSITY, QR_DEFAULT_LENS_FLARE, 100.0f},
		{"Motion blur", QR_DEFAULT_MOTIONBLUR_INTENSITY, QR_SLIDER_MAX_MOTIONBLUR_INTENSITY, QR_DEFAULT_MOTIONBLUR, 100.0f},
		{"Chromatic ab.", QR_DEFAULT_CHROMATIC_ABERRATION, QR_SLIDER_MAX_CHROMATIC_ABERRATION, 1.0f, 100.0f},
		{"Water drops", QR_DEFAULT_WATERDROPS_INTENSITY, QR_SLIDER_MAX_WATERDROPS_INTENSITY, QR_DEFAULT_WATERDROPS, 100.0f},
	};

	for (size_t i = 0; i < sizeof (cases) / sizeof (cases[0]); i++)
	{
		const int   enabled = cases[i].enable_val > 0.5f ? 1 : 0;
		const float pct = qrGetEffectsSliderPercent (cases[i].value, cases[i].maximum, enabled);
		CHECK (fabsf (pct - cases[i].expected_percent) < 1e-4f,
		       "%s default slider percent mismatch: got %.4f, expected %.4f",
		       cases[i].name, pct, cases[i].expected_percent);
	}

	const QrEffectsDefaults sdk_defaults = qrGetDefaultEffectsSettings ();
	CHECK (sdk_defaults.tonemapType == (int)QR_TONEMAP_MODE_SDR, "SDK default tonemap must be SDR (5)");
	CHECK (sdk_defaults.hdrDisplayMode == (int)QR_HDR_DISPLAY_MODE_OFF, "SDK default HDR mode must be Off (0)");
	CHECK (fabsf (sdk_defaults.tonemapChroma - QR_DEFAULT_TONEMAP_CHROMA) < 1e-6f,
	       "SDK default tonemap chroma mismatch");
	CHECK (fabsf (sdk_defaults.tonemapDesaturation - QR_DEFAULT_TONEMAP_DESAT) < 1e-6f,
	       "SDK default tonemap desaturation mismatch");
}

static void Test_DefaultStringParity (void)
{
	const default_str_case_t str_cases[] = {
		{"rt_bloom", QR_DEFAULT_BLOOM_STR, QR_DEFAULT_BLOOM},
		{"rt_bloom_intensity", QR_DEFAULT_BLOOM_INTENSITY_STR, QR_DEFAULT_BLOOM_INTENSITY},
		{"rt_bloom_quality", QR_DEFAULT_BLOOM_QUALITY_STR, QR_DEFAULT_BLOOM_QUALITY},
		{"rt_dof_near", QR_DEFAULT_DOF_NEAR_STR, QR_DEFAULT_DOF_NEAR},
		{"rt_tonemap", QR_DEFAULT_TONEMAP_STR, QR_DEFAULT_TONEMAP},
		{"rt_tonemap_power", QR_DEFAULT_TONEMAP_POWER_STR, QR_DEFAULT_TONEMAP_POWER},
		{"rt_tonemap_white", QR_DEFAULT_TONEMAP_WHITE_POINT_STR, QR_DEFAULT_TONEMAP_WHITE_POINT},
		{"rt_tonemap_chroma", QR_DEFAULT_TONEMAP_CHROMA_STR, QR_DEFAULT_TONEMAP_CHROMA},
		{"rt_tonemap_desat", QR_DEFAULT_TONEMAP_DESAT_STR, QR_DEFAULT_TONEMAP_DESAT},
		{"rt_hdr_mode", QR_DEFAULT_HDR_MODE_STR, QR_DEFAULT_HDR_MODE},
		{"rt_hdr_peak_nits", QR_DEFAULT_HDR_PEAK_NITS_STR, QR_DEFAULT_HDR_PEAK_NITS},
		{"rt_hdr_paper_white", QR_DEFAULT_HDR_PAPER_WHITE_STR, QR_DEFAULT_HDR_PAPER_WHITE},
		{"rt_exposure_bias", QR_DEFAULT_EXPOSURE_BIAS_STR, QR_DEFAULT_EXPOSURE_BIAS},
		{"rt_exposure_low_percentile", QR_DEFAULT_EXPOSURE_LOW_PERCENTILE_STR, QR_DEFAULT_EXPOSURE_LOW_PERCENTILE},
		{"rt_exposure_high_percentile", QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE_STR, QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE},
		{"rt_exposure_min_luminance", QR_DEFAULT_EXPOSURE_MIN_LUMINANCE_STR, QR_DEFAULT_EXPOSURE_MIN_LUMINANCE},
		{"rt_exposure_max_luminance", QR_DEFAULT_EXPOSURE_MAX_LUMINANCE_STR, QR_DEFAULT_EXPOSURE_MAX_LUMINANCE},
		{"rt_ef_damage", QR_DEFAULT_EF_DAMAGE_STR, QR_DEFAULT_EF_DAMAGE},
		{"rt_ef_damage_strength", QR_DEFAULT_EF_DAMAGE_STRENGTH_STR, QR_DEFAULT_EF_DAMAGE_STRENGTH},
		{"rt_ef_liquid", QR_DEFAULT_EF_LIQUID_STR, QR_DEFAULT_EF_LIQUID},
		{"rt_ef_liquid_strength", QR_DEFAULT_EF_LIQUID_STRENGTH_STR, QR_DEFAULT_EF_LIQUID_STRENGTH},
		{"rt_sharpen", QR_DEFAULT_SHARPEN_STR, QR_DEFAULT_SHARPEN},
		{"rt_sharpen_strength", QR_DEFAULT_SHARPEN_STRENGTH_STR, QR_DEFAULT_SHARPEN_STRENGTH},
		{"rt_vignette", QR_DEFAULT_VIGNETTE_STR, QR_DEFAULT_VIGNETTE},
		{"rt_filmgrain", QR_DEFAULT_FILMGRAIN_STR, QR_DEFAULT_FILMGRAIN},
		{"rt_local_exposure", QR_DEFAULT_LOCAL_EXPOSURE_STR, QR_DEFAULT_LOCAL_EXPOSURE},
		{"rt_lens_flare", QR_DEFAULT_LENS_FLARE_STR, QR_DEFAULT_LENS_FLARE},
		{"rt_lens_flare_intensity", QR_DEFAULT_LENS_FLARE_INTENSITY_STR, QR_DEFAULT_LENS_FLARE_INTENSITY},
		{"rt_distortion", QR_DEFAULT_DISTORTION_STR, QR_DEFAULT_DISTORTION},
		{"rt_motionblur", QR_DEFAULT_MOTIONBLUR_STR, QR_DEFAULT_MOTIONBLUR},
		{"rt_motionblur_intensity", QR_DEFAULT_MOTIONBLUR_INTENSITY_STR, QR_DEFAULT_MOTIONBLUR_INTENSITY},
		{"rt_chromatic_aberration", QR_DEFAULT_CHROMATIC_ABERRATION_STR, QR_DEFAULT_CHROMATIC_ABERRATION},
		{"rt_waterdrops", QR_DEFAULT_WATERDROPS_STR, QR_DEFAULT_WATERDROPS},
		{"rt_waterdrops_intensity", QR_DEFAULT_WATERDROPS_INTENSITY_STR, QR_DEFAULT_WATERDROPS_INTENSITY},
	};

	for (size_t i = 0; i < sizeof (str_cases) / sizeof (str_cases[0]); i++)
	{
		char       *endptr = NULL;
		const float parsed = strtof (str_cases[i].str, &endptr);
		CHECK (endptr != str_cases[i].str && *endptr == '\0',
		       "%s default string '%s' must parse cleanly", str_cases[i].name, str_cases[i].str);
		CHECK (fabsf (parsed - str_cases[i].value) < 1e-6f,
		       "%s string value %.6f must match numeric default %.6f",
		       str_cases[i].name, parsed, str_cases[i].value);
	}
}

static int AppendChecked (char *out, size_t out_size, size_t *io_len, const char *src)
{
	while (*src != '\0')
	{
		if (*io_len + 1u >= out_size)
			return 0;
		out[(*io_len)++] = *src++;
	}
	out[*io_len] = '\0';
	return 1;
}

static int BuildCfgPath (char *out, size_t out_size, const char *root, const char *suffix)
{
	size_t len = 0u;
	return out_size > 0u &&
	       AppendChecked (out, out_size, &len, root) &&
	       AppendChecked (out, out_size, &len, suffix);
}

static char *SkipSpaces (char *p)
{
	while (*p == ' ' || *p == '\t')
		p++;
	return p;
}

static char *ScanTokenEnd (char *p)
{
	while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		p++;
	return p;
}

static int ParseCfgCvarLine (char *line, const char **name_out, const char **val_out)
{
	char *name_start = SkipSpaces (line);
	char *name_end = ScanTokenEnd (name_start);
	if (name_end == name_start)
		return 0;

	char *q = SkipSpaces (name_end);
	if (*q != '"')
		return 0;

	*name_end = '\0';
	q++;
	char *val_end = strchr (q, '"');
	if (val_end == NULL || val_end == q)
		return 0;

	*val_end = '\0';
	*name_out = name_start;
	*val_out = q;
	return 1;
}

static FILE *OpenDefaultCfg (const char *source_dir)
{
	const char *roots[4];
	size_t      count = 0;

	if (source_dir != NULL && source_dir[0] != '\0')
		roots[count++] = source_dir;
	roots[count++] = ".";
	roots[count++] = "..";
	roots[count++] = "../..";

	for (size_t i = 0; i < count; i++)
	{
		char path[1024];
		if (!BuildCfgPath (path, sizeof (path), roots[i], "/Misc/default.cfg"))
			continue;
		FILE *f = fopen (path, "r");
		if (f != NULL)
			return f;
	}
	return NULL;
}

static void Test_ShippedDefaultCfgParity (const char *source_dir)
{
	const default_str_case_t expected[] = {
		{"rt_bloom", QR_DEFAULT_BLOOM_STR, QR_DEFAULT_BLOOM},
		{"rt_bloom_intensity", QR_DEFAULT_BLOOM_INTENSITY_STR, QR_DEFAULT_BLOOM_INTENSITY},
		{"rt_bloom_quality", QR_DEFAULT_BLOOM_QUALITY_STR, QR_DEFAULT_BLOOM_QUALITY},
		{"rt_dof_near", QR_DEFAULT_DOF_NEAR_STR, QR_DEFAULT_DOF_NEAR},
		{"rt_tonemap", QR_DEFAULT_TONEMAP_STR, QR_DEFAULT_TONEMAP},
		{"rt_tonemap_power", QR_DEFAULT_TONEMAP_POWER_STR, QR_DEFAULT_TONEMAP_POWER},
		{"rt_tonemap_white", QR_DEFAULT_TONEMAP_WHITE_POINT_STR, QR_DEFAULT_TONEMAP_WHITE_POINT},
		{"rt_tonemap_chroma", QR_DEFAULT_TONEMAP_CHROMA_STR, QR_DEFAULT_TONEMAP_CHROMA},
		{"rt_tonemap_desat", QR_DEFAULT_TONEMAP_DESAT_STR, QR_DEFAULT_TONEMAP_DESAT},
		{"rt_hdr_mode", QR_DEFAULT_HDR_MODE_STR, QR_DEFAULT_HDR_MODE},
		{"rt_hdr_peak_nits", QR_DEFAULT_HDR_PEAK_NITS_STR, QR_DEFAULT_HDR_PEAK_NITS},
		{"rt_hdr_paper_white", QR_DEFAULT_HDR_PAPER_WHITE_STR, QR_DEFAULT_HDR_PAPER_WHITE},
		{"rt_exposure_bias", QR_DEFAULT_EXPOSURE_BIAS_STR, QR_DEFAULT_EXPOSURE_BIAS},
		{"rt_exposure_low_percentile", QR_DEFAULT_EXPOSURE_LOW_PERCENTILE_STR, QR_DEFAULT_EXPOSURE_LOW_PERCENTILE},
		{"rt_exposure_high_percentile", QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE_STR, QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE},
		{"rt_exposure_min_luminance", QR_DEFAULT_EXPOSURE_MIN_LUMINANCE_STR, QR_DEFAULT_EXPOSURE_MIN_LUMINANCE},
		{"rt_exposure_max_luminance", QR_DEFAULT_EXPOSURE_MAX_LUMINANCE_STR, QR_DEFAULT_EXPOSURE_MAX_LUMINANCE},
		{"rt_ef_damage", QR_DEFAULT_EF_DAMAGE_STR, QR_DEFAULT_EF_DAMAGE},
		{"rt_ef_damage_strength", QR_DEFAULT_EF_DAMAGE_STRENGTH_STR, QR_DEFAULT_EF_DAMAGE_STRENGTH},
		{"rt_ef_liquid", QR_DEFAULT_EF_LIQUID_STR, QR_DEFAULT_EF_LIQUID},
		{"rt_ef_liquid_strength", QR_DEFAULT_EF_LIQUID_STRENGTH_STR, QR_DEFAULT_EF_LIQUID_STRENGTH},
		{"rt_sharpen", QR_DEFAULT_SHARPEN_STR, QR_DEFAULT_SHARPEN},
		{"rt_sharpen_strength", QR_DEFAULT_SHARPEN_STRENGTH_STR, QR_DEFAULT_SHARPEN_STRENGTH},
		{"rt_vignette", QR_DEFAULT_VIGNETTE_STR, QR_DEFAULT_VIGNETTE},
		{"rt_filmgrain", QR_DEFAULT_FILMGRAIN_STR, QR_DEFAULT_FILMGRAIN},
		{"rt_local_exposure", QR_DEFAULT_LOCAL_EXPOSURE_STR, QR_DEFAULT_LOCAL_EXPOSURE},
		{"rt_lens_flare", QR_DEFAULT_LENS_FLARE_STR, QR_DEFAULT_LENS_FLARE},
		{"rt_lens_flare_intensity", QR_DEFAULT_LENS_FLARE_INTENSITY_STR, QR_DEFAULT_LENS_FLARE_INTENSITY},
		{"rt_distortion", QR_DEFAULT_DISTORTION_STR, QR_DEFAULT_DISTORTION},
		{"rt_motionblur", QR_DEFAULT_MOTIONBLUR_STR, QR_DEFAULT_MOTIONBLUR},
		{"rt_motionblur_intensity", QR_DEFAULT_MOTIONBLUR_INTENSITY_STR, QR_DEFAULT_MOTIONBLUR_INTENSITY},
		{"rt_chromatic_aberration", QR_DEFAULT_CHROMATIC_ABERRATION_STR, QR_DEFAULT_CHROMATIC_ABERRATION},
		{"rt_waterdrops", QR_DEFAULT_WATERDROPS_STR, QR_DEFAULT_WATERDROPS},
		{"rt_waterdrops_intensity", QR_DEFAULT_WATERDROPS_INTENSITY_STR, QR_DEFAULT_WATERDROPS_INTENSITY},
	};
	int found[sizeof (expected) / sizeof (expected[0])] = {0};

	FILE *f = OpenDefaultCfg (source_dir);
	CHECK (f != NULL, "Misc/default.cfg must be readable for shipped default parity check");
	if (f == NULL)
		return;

	char line[512];
	while (fgets (line, sizeof (line), f) != NULL)
	{
		const char *name = NULL;
		const char *raw_val = NULL;
		if (!ParseCfgCvarLine (line, &name, &raw_val))
			continue;
		for (size_t i = 0; i < sizeof (expected) / sizeof (expected[0]); i++)
		{
			if (strcmp (name, expected[i].name) == 0)
			{
				found[i] = 1;
				char       *endptr = NULL;
				const float parsed = strtof (raw_val, &endptr);
				CHECK (endptr != raw_val && *endptr == '\0' && fabsf (parsed - expected[i].value) < 1e-5f,
				       "Misc/default.cfg %s='%s' must match expected %.6f",
				       expected[i].name, raw_val, expected[i].value);
			}
		}
	}
	fclose (f);

	for (size_t i = 0; i < sizeof (expected) / sizeof (expected[0]); i++)
	{
		CHECK (found[i] == 1, "Misc/default.cfg must define %s", expected[i].name);
	}
}

static void Test_C99SdkPolicySmoke (void)
{
	CHECK (qrGetTonemapMenuValueAt (0) == (int)QR_TONEMAP_MODE_SDR, "C caller sees SDR first");
	CHECK (strcmp (qrGetTonemapMenuLabel ((int)QR_TONEMAP_MODE_SDR), "SDR") == 0, "C caller gets SDR label");
	CHECK (qrStepTonemapMenuValue ((int)QR_TONEMAP_MODE_SDR, -1) == (int)QR_TONEMAP_MODE_OFF,
	       "C caller steps cyclic backwards to Off");
	CHECK (strcmp (qrGetHdrDisplayMenuLabel (0, 0), "Not Available") == 0, "C caller sees Not Available");
	CHECK (qrToggleHdrDisplayMenuMode (1, 0) == (int)QR_HDR_DISPLAY_MODE_AUTO, "C caller toggles HDR to Auto");
	CHECK (qrIsLegacyExposureMeteringTuple (70.0f, 90.0f, 0.02f, 1.0f) == 1, "C caller detects legacy tuple");
}

int main (int argc, char **argv)
{
	Test_EffectsSliderDefaults ();
	Test_DefaultStringParity ();
	Test_ShippedDefaultCfgParity (argc > 1 ? argv[1] : NULL);
	Test_C99SdkPolicySmoke ();

	printf ("rt_effects_defaults_tests: %d check(s), %d failure(s)\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
