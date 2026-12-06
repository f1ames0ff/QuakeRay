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

/* Fast regression suite of the id Tech 8 host policy: the q2LightStatsMode gating, the menu step of
   rt_final_gather_quality and the parity of the shipped/benchmark configs with the cvar defaults
   of gl_vidsdl.c (argv[1] is the source tree). */

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rt_idtech8_policy.h"

static int g_failures = 0;
static int g_checks = 0;

static void ReportFailure (const char *file, int line, const char *fmt, ...)
{
	va_list ap;
	printf ("FAIL %s:%d: ", file, line);
	va_start (ap, fmt);
	vprintf (fmt, ap);
	va_end (ap);
	putchar ('\n');
}

static size_t CopySlice (char *dst, size_t dst_size, const char *src, size_t len)
{
	if (dst_size == 0)
		return 0;
	const size_t n = len < dst_size - 1 ? len : dst_size - 1;
	for (size_t i = 0; i < n; i++)
		dst[i] = src[i];
	dst[n] = '\0';
	return n;
}

static size_t AppendStr (char *dst, size_t dst_size, size_t pos, const char *src)
{
	if (pos >= dst_size)
		return pos;
	return pos + CopySlice (dst + pos, dst_size - pos, src, strlen (src));
}

#define CHECK(condition, ...)                                 \
	do                                                        \
	{                                                         \
		g_checks++;                                           \
		if (!(condition))                                     \
		{                                                     \
			g_failures++;                                     \
			ReportFailure (__FILE__, __LINE__, __VA_ARGS__);  \
		}                                                     \
	} while (0)

static void TestLightStatsGating (void)
{
	/* Raw cvar mapping passes valid [0, 4] modes through; out-of-range values fall back to 0. */
	CHECK (RT_Q2LightStatsCvarMode (0.0f) == 0u, "mode 0");
	CHECK (RT_Q2LightStatsCvarMode (1.0f) == 1u, "mode 1");
	CHECK (RT_Q2LightStatsCvarMode (3.0f) == 3u, "mode 3");
	CHECK (RT_Q2LightStatsCvarMode (4.0f) == 4u, "mode 4");
	CHECK (RT_Q2LightStatsCvarMode (2.5f) == 2u, "fractional truncates");
	CHECK (RT_Q2LightStatsCvarMode (-1.0f) == 0u, "negative falls back to 0");
	CHECK (RT_Q2LightStatsCvarMode (5.0f) == 0u, "above 4 falls back to 0");
	CHECK (RT_Q2LightStatsCvarMode (NAN) == 0u, "NaN falls back to 0");

	/* Shipped id Tech 8 stack: nothing accumulates the statistics, so the renderer gets 0. */
	for (int mode = 0; mode <= 4; mode++)
		CHECK (RT_EffectiveQ2LightStatsMode ((float)mode, 1, 1) == 0u, "restir+FG gates mode %d to 0", mode);

	/* Legacy paths that accumulate and read the statistics keep the cvar. */
	CHECK (RT_EffectiveQ2LightStatsMode (1.0f, 0, 1) == 1u, "restir off keeps stats");
	CHECK (RT_EffectiveQ2LightStatsMode (1.0f, 1, 0) == 1u, "final gather off keeps stats");
	CHECK (RT_EffectiveQ2LightStatsMode (1.0f, 0, 0) == 1u, "both off keeps stats");
	CHECK (RT_EffectiveQ2LightStatsMode (4.0f, 0, 1) == 4u, "restir off keeps non-atomic mode");
	CHECK (RT_EffectiveQ2LightStatsMode (0.0f, 0, 0) == 0u, "explicit 0 stays 0");
}

static void TestMenuPolicy (void)
{
	CHECK (RT_LegacyGiLevelActive (1) == 0, "rt_gi_level is bypassed while final gather is on");
	CHECK (RT_LegacyGiLevelActive (0) == 1, "rt_gi_level drives the legacy pass when final gather is off");

	CHECK (RT_StepFinalGatherQuality (0, 1) == 1, "half -> quarter");
	CHECK (RT_StepFinalGatherQuality (1, 1) == 0, "quarter wraps to half");
	CHECK (RT_StepFinalGatherQuality (0, -1) == 1, "half steps back to quarter");
	CHECK (RT_StepFinalGatherQuality (1, -1) == 0, "quarter steps back to half");
	CHECK (RT_StepFinalGatherQuality (7, 1) == 0, "out-of-range value is clamped before stepping");
	CHECK (RT_StepFinalGatherQuality (-3, 1) == 1, "negative value is clamped before stepping");
}

static char *ReadFile (const char *root, const char *relative)
{
	char   path[4096];
	size_t pos = AppendStr (path, sizeof (path), 0, root);
	pos = AppendStr (path, sizeof (path), pos, "/");
	AppendStr (path, sizeof (path), pos, relative);

	FILE *f = fopen (path, "rb");
	if (!f)
	{
		CHECK (0, "cannot open %s", path);
		return NULL;
	}

	fseek (f, 0, SEEK_END);
	const long size = ftell (f);
	fseek (f, 0, SEEK_SET);

	char *data = (char *)malloc ((size_t)size + 1u);
	const size_t got = fread (data, 1, (size_t)size, f);
	data[got] = '\0';
	fclose (f);
	return data;
}

/* Value of CVAR_DEF_T (name, "value") in gl_vidsdl.c. */
static int FindCvarDefault (const char *source, const char *name, char *out, size_t out_size)
{
	char   needle[256];
	size_t pos = AppendStr (needle, sizeof (needle), 0, "CVAR_DEF_T (");
	pos = AppendStr (needle, sizeof (needle), pos, name);
	AppendStr (needle, sizeof (needle), pos, ", \"");

	const char *hit = strstr (source, needle);
	if (!hit)
		return 0;

	hit += strlen (needle);
	const char *end = strchr (hit, '"');
	if (!end || (size_t)(end - hit) >= out_size)
		return 0;

	CopySlice (out, out_size, hit, (size_t)(end - hit));
	return 1;
}

static void ExtractCfgToken (const char *v, char *out, size_t out_size)
{
	while (*v == ' ' || *v == '\t' || *v == '"')
		v++;

	size_t n = 0;
	while (v[n] && v[n] != '"' && v[n] != '\n' && v[n] != '\r' && !isspace ((unsigned char)v[n]) && n + 1 < out_size)
		n++;

	CopySlice (out, out_size, v, n);
}

/* Last value a config assigns to name ("name value" or "name \"value\""); 0 when absent. */
static int FindCfgValue (const char *cfg, const char *name, char *out, size_t out_size)
{
	const size_t name_len = strlen (name);
	int			 found = 0;

	for (const char *line = cfg; line && *line;)
	{
		const char *next = strchr (line, '\n');
		while (*line == ' ' || *line == '\t')
			line++;

		if (strncmp (line, name, name_len) == 0 && (line[name_len] == ' ' || line[name_len] == '\t'))
		{
			ExtractCfgToken (line + name_len, out, out_size);
			found = 1;
		}

		line = next ? next + 1 : NULL;
	}

	return found;
}

static int SameNumber (const char *a, const char *b)
{
	return fabs (atof (a) - atof (b)) < 1e-6;
}

/* Cvars of the shipped id Tech 8 lighting stack: a config that sets one must agree with the engine
   default, otherwise "reset to defaults" (exec default.cfg) silently runs a different renderer. */
static const char *const kIdTech8StackCvars[] = {
	"rt_restir",
	"rt_restir_candidates",
	"rt_restir_gi",
	"rt_final_gather",
	"rt_final_gather_quality",
	"rt_light_grid",
	"rt_light_volume",
	"rt_radiance_cache",
	"rt_radiance_cache_split",
	"rt_ssdo",
	"rt_async_compute",
	"rt_transparency_froxel",
	"rt_q2_lightstats",
	"rt_cluster_dlights",
	"rt_cluster_incremental",
	"rt_cluster_sampling",
	"rt_cluster_water_cross",
	"rt_cluster_assert",
};

typedef struct cvar_expectation_s
{
	const char *name;
	const char *expected;
} cvar_expectation_t;

static void TestShippedDefaultsAndVersion (const char *root, const char *vidsdl, const char *defcfg)
{
	static const cvar_expectation_t kExpectedDefaults[] = {
		{"rt_restir", "1"},
		{"rt_light_grid", "1"},
		{"rt_light_volume", "1"},
		{"rt_radiance_cache", "1"},
		{"rt_radiance_cache_split", "1"},
		{"rt_final_gather", "1"},
		{"rt_final_gather_quality", "0"},
		{"rt_ssdo", "1"},
		{"rt_async_compute", "1"},
		{"rt_transparency_froxel", "1"},
		{"rt_restir_gi", "0"},
		{"rt_worldclusters_grid", "1"},
		{"rt_cluster_dlights", "0"},
		{"rt_cluster_incremental", "0"},
		{"rt_cluster_sampling", "0"},
		{"rt_cluster_water_cross", "0"},
		{"rt_cluster_assert", "0"},
		{"rt_q2_lightstats", "0"},
	};
	char value[128];
	char cfg_value[128];

	for (size_t i = 0; i < sizeof (kExpectedDefaults) / sizeof (kExpectedDefaults[0]); i++)
	{
		const char *name = kExpectedDefaults[i].name;
		const char *want = kExpectedDefaults[i].expected;
		CHECK (
			FindCvarDefault (vidsdl, name, value, sizeof (value)) && SameNumber (value, want),
			"%s engine default must be %s", name, want);
		CHECK (
			FindCfgValue (defcfg, name, cfg_value, sizeof (cfg_value)) && SameNumber (cfg_value, want),
			"Misc/default.cfg must set %s to %s", name, want);
	}

	char *qdef = ReadFile (root, "Quake/quakedef.h");
	if (qdef)
	{
		CHECK (strstr (qdef, "#define ENGINE_VERSION   0.70") != NULL, "quakedef.h must bump ENGINE_VERSION to 0.70");
		CHECK (strstr (qdef, "#define ENGINE_VER_PATCH 0") != NULL, "quakedef.h must set ENGINE_VER_PATCH 0");
		free (qdef);
	}

	char *rc = ReadFile (root, "Windows/QuakeRay.rc");
	if (rc)
	{
		CHECK (strstr (rc, "FILEVERSION 0,70,0,0") != NULL, "QuakeRay.rc FILEVERSION must be 0,70,0,0");
		CHECK (strstr (rc, "\"0.70.0\"") != NULL, "QuakeRay.rc FileVersion/ProductVersion must be 0.70.0");
		free (rc);
	}
}

static void CheckCfgZero (const char *name, const char *cfg, const char *key)
{
	char cfg_value[128];
	if (FindCfgValue (cfg, key, cfg_value, sizeof (cfg_value)))
		CHECK (SameNumber (cfg_value, "0"), "%s must set %s 0 (found %s)", name, key, cfg_value);
}

static void TestPerfProfileParity (const char *root)
{
	/* Benchmark profiles must measure the shipped direct-lighting path. */
	static const char *const kPerfProfiles[] = {
		"tests/perf/qr_medium.cfg",
		"tests/perf/qr_audit_max.cfg",
		"tests/perf/qr_perf_common.cfg",
		"tests/perf/qr_perf_gpumax.cfg",
		"tests/perf/qr_perf_cpumax.cfg",
	};
	char cfg_value[128];

	for (size_t i = 0; i < sizeof (kPerfProfiles) / sizeof (kPerfProfiles[0]); i++)
	{
		char *cfg = ReadFile (root, kPerfProfiles[i]);
		if (!cfg)
			continue;

		if (FindCfgValue (cfg, "rt_restir", cfg_value, sizeof (cfg_value)))
			CHECK (SameNumber (cfg_value, "1"), "%s sets rt_restir %s, the shipped stack is 1", kPerfProfiles[i], cfg_value);
		if (FindCfgValue (cfg, "rt_final_gather", cfg_value, sizeof (cfg_value)))
			CHECK (SameNumber (cfg_value, "1"), "%s turns final gather off", kPerfProfiles[i]);
		if (i < 2)
		{
			CheckCfgZero (kPerfProfiles[i], cfg, "rt_q2_lightstats");
			CheckCfgZero (kPerfProfiles[i], cfg, "rt_cluster_dlights");
			CheckCfgZero (kPerfProfiles[i], cfg, "rt_cluster_incremental");
			CheckCfgZero (kPerfProfiles[i], cfg, "rt_cluster_sampling");
			CheckCfgZero (kPerfProfiles[i], cfg, "rt_cluster_water_cross");
		}

		free (cfg);
	}
}

static void TestConfigParity (const char *root)
{
	char *vidsdl = ReadFile (root, "Quake/gl_vidsdl.c");
	char *defcfg = ReadFile (root, "Misc/default.cfg");
	if (!vidsdl || !defcfg)
	{
		free (vidsdl);
		free (defcfg);
		return;
	}

	char value[128];
	char cfg_value[128];

	/* The engine defaults are the shipped stack. */
	TestShippedDefaultsAndVersion (root, vidsdl, defcfg);

	for (size_t i = 0; i < sizeof (kIdTech8StackCvars) / sizeof (kIdTech8StackCvars[0]); i++)
	{
		const char *name = kIdTech8StackCvars[i];
		const int	has_default = FindCvarDefault (vidsdl, name, value, sizeof (value));
		const int	has_cfg = FindCfgValue (defcfg, name, cfg_value, sizeof (cfg_value));
		CHECK (has_default, "%s has no CVAR_DEF_T default", name);
		CHECK (has_cfg, "Misc/default.cfg must define %s", name);

		if (has_default && has_cfg)
			CHECK (SameNumber (cfg_value, value), "Misc/default.cfg sets %s \"%s\" but the engine default is \"%s\"", name, cfg_value, value);
	}

	TestPerfProfileParity (root);

	/* The benchmark validators expect the same ReSTIR state the profiles set. */
	static const char *const kRunners[] = {"tests/perf/run_stress.py", "tests/perf/run_map_suite.py"};
	for (size_t i = 0; i < sizeof (kRunners) / sizeof (kRunners[0]); i++)
	{
		char *runner = ReadFile (root, kRunners[i]);
		if (!runner)
			continue;

		CHECK (
			strstr (runner, "\"--expected-restir\", type=int, choices=(0, 1), default=1)") != NULL,
			"%s must default --expected-restir to 1", kRunners[i]);
		free (runner);
	}

	/* The options menu exposes the id Tech 8 gather, not only the legacy rt_gi_level. */
	char *menu = ReadFile (root, "Quake/menu.c");
	if (menu)
	{
		CHECK (strstr (menu, "Cvar_SetValueQuick (&rt_final_gather,") != NULL, "menu must toggle rt_final_gather");
		CHECK (strstr (menu, "Cvar_SetValueQuick (&rt_final_gather_quality,") != NULL, "menu must step rt_final_gather_quality");
		CHECK (strstr (menu, "RT_LegacyGiLevelActive (CVAR_TO_BOOL (rt_final_gather))") != NULL, "menu must gate legacy rt_gi_level on final gather");
		free (menu);
	}

	/* The renderer receives the gated statistics mode. */
	CHECK (strstr (vidsdl, "RT_EffectiveQ2LightStatsMode (") != NULL, "gl_vidsdl.c must gate q2LightStatsMode");

	free (vidsdl);
	free (defcfg);
}

int main (int argc, char **argv)
{
	TestLightStatsGating ();
	TestMenuPolicy ();

	if (argc > 1)
		TestConfigParity (argv[1]);
	else
		CHECK (0, "usage: rt_idtech8_policy_tests <source-dir>");

	printf ("rt_idtech8_policy_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
