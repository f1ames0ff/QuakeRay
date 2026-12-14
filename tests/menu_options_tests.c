/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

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

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "menu_options_logic.h"

static int test_failures = 0;

#define EXPECT_INT_EQ(actual, expected, msg)                                                                           \
	do                                                                                                                 \
	{                                                                                                                  \
		int a_ = (actual);                                                                                             \
		int e_ = (expected);                                                                                           \
		if (a_ != e_)                                                                                                  \
		{                                                                                                              \
			fprintf (stderr, "FAIL: %s (expected %d, got %d)\n", (msg), e_, a_);                                       \
			test_failures++;                                                                                           \
		}                                                                                                              \
	} while (0)

#define EXPECT_FLOAT_EQ(actual, expected, msg)                                                                         \
	do                                                                                                                 \
	{                                                                                                                  \
		float a_ = (actual);                                                                                           \
		float e_ = (expected);                                                                                         \
		if (fabsf (a_ - e_) > 1e-5f)                                                                                   \
		{                                                                                                              \
			fprintf (stderr, "FAIL: %s (expected %.6f, got %.6f)\n", (msg), (double) e_, (double) a_);                 \
			test_failures++;                                                                                           \
		}                                                                                                              \
	} while (0)

#define EXPECT_STR_EQ(actual, expected, msg)                                                                           \
	do                                                                                                                 \
	{                                                                                                                  \
		const char *a_ = (actual);                                                                                     \
		const char *e_ = (expected);                                                                                   \
		if (!a_ || !e_ || strcmp (a_, e_) != 0)                                                                        \
		{                                                                                                              \
			fprintf (stderr, "FAIL: %s (expected \"%s\", got \"%s\")\n", (msg), e_ ? e_ : "(null)", a_ ? a_ : "(null)"); \
			test_failures++;                                                                                           \
		}                                                                                                              \
	} while (0)

static void Test_HudDetail (void)
{
	float vs = 110.0f;
	int   minimal = 0;
	int   idx;

	EXPECT_INT_EQ (MenuOpt_HudDetailFromCvars (100.0f, 0), MENU_HUD_DETAIL_CLASSIC_FULL, "viewsize 100 -> classic full");
	EXPECT_INT_EQ (MenuOpt_HudDetailFromCvars (110.0f, 0), MENU_HUD_DETAIL_CLASSIC, "viewsize 110,0 -> classic");
	EXPECT_INT_EQ (MenuOpt_HudDetailFromCvars (110.0f, 1), MENU_HUD_DETAIL_MINIMAL, "viewsize 110,1 -> minimal");
	EXPECT_INT_EQ (MenuOpt_HudDetailFromCvars (120.0f, 0), MENU_HUD_DETAIL_NONE, "viewsize 120,0 -> none");
	EXPECT_INT_EQ (MenuOpt_HudDetailFromCvars (120.0f, 1), MENU_HUD_DETAIL_NONE, "viewsize 120,1 -> none");

	EXPECT_STR_EQ (MenuOpt_HudDetailName (100.0f, 0), "classic full", "name classic full");
	EXPECT_STR_EQ (MenuOpt_HudDetailName (110.0f, 0), "classic", "name classic");
	EXPECT_STR_EQ (MenuOpt_HudDetailName (110.0f, 1), "minimal", "name minimal");
	EXPECT_STR_EQ (MenuOpt_HudDetailName (120.0f, 0), "none", "name none");

	/* Regression test: Left from 'none' must go cleanly to 'minimal', never get stuck */
	idx = MenuOpt_StepHudDetail (120.0f, 0, -1, &vs, &minimal);
	EXPECT_INT_EQ (idx, MENU_HUD_DETAIL_MINIMAL, "none + Left -> minimal idx");
	EXPECT_FLOAT_EQ (vs, 110.0f, "none + Left -> viewsize 110");
	EXPECT_INT_EQ (minimal, 1, "none + Left -> hud_minimal 1");

	/* Backward wrap around full cycle */
	idx = MenuOpt_StepHudDetail (vs, minimal, -1, &vs, &minimal);
	EXPECT_INT_EQ (idx, MENU_HUD_DETAIL_CLASSIC, "minimal + Left -> classic idx");
	EXPECT_FLOAT_EQ (vs, 110.0f, "minimal + Left -> viewsize 110");
	EXPECT_INT_EQ (minimal, 0, "minimal + Left -> hud_minimal 0");

	idx = MenuOpt_StepHudDetail (vs, minimal, -1, &vs, &minimal);
	EXPECT_INT_EQ (idx, MENU_HUD_DETAIL_CLASSIC_FULL, "classic + Left -> classic full idx");
	EXPECT_FLOAT_EQ (vs, 100.0f, "classic + Left -> viewsize 100");
	EXPECT_INT_EQ (minimal, 0, "classic + Left -> hud_minimal 0");

	idx = MenuOpt_StepHudDetail (vs, minimal, -1, &vs, &minimal);
	EXPECT_INT_EQ (idx, MENU_HUD_DETAIL_NONE, "classic full + Left -> wrap to none");
	EXPECT_FLOAT_EQ (vs, 120.0f, "classic full + Left -> viewsize 120");
	EXPECT_INT_EQ (minimal, 0, "classic full + Left -> hud_minimal 0");

	/* Forward wrap from 'none' -> 'classic full' */
	idx = MenuOpt_StepHudDetail (vs, minimal, 1, &vs, &minimal);
	EXPECT_INT_EQ (idx, MENU_HUD_DETAIL_CLASSIC_FULL, "none + Right -> wrap to classic full");
	EXPECT_FLOAT_EQ (vs, 100.0f, "none + Right -> viewsize 100");
	EXPECT_INT_EQ (minimal, 0, "none + Right -> hud_minimal 0");

	/* Zero dir and NULL pointers safety */
	idx = MenuOpt_StepHudDetail (110.0f, 1, 0, NULL, NULL);
	EXPECT_INT_EQ (idx, MENU_HUD_DETAIL_MINIMAL, "dir=0 keeps minimal and handles NULL outputs");
}

static void Test_QualityLadder (void)
{
	/* Bloom & Light shafts have max_level=2 (0=low, 1=medium, 2=high) */
	EXPECT_INT_EQ (MenuOpt_ClampQuality (-2, 2), 0, "negative clamps to 0");
	EXPECT_INT_EQ (MenuOpt_ClampQuality (3, 2), 2, "bloom raw 3 clamps to 2");
	EXPECT_STR_EQ (MenuOpt_QualityName (3, 2), "high", "bloom raw 3 never prints ultra");
	EXPECT_STR_EQ (MenuOpt_QualityName (4, 2), "high", "bloom raw 4 never prints extreme");
	EXPECT_INT_EQ (MenuOpt_StepQuality (2, 1, 2), 2, "step up at max=2 clamps to 2");
	EXPECT_INT_EQ (MenuOpt_StepQuality (0, -1, 2), 0, "step down at min clamps to 0");

	/* God rays have max_level=4 (low..extreme) */
	EXPECT_STR_EQ (MenuOpt_QualityName (0, 4), "low", "quality 0 name");
	EXPECT_STR_EQ (MenuOpt_QualityName (1, 4), "medium", "quality 1 name");
	EXPECT_STR_EQ (MenuOpt_QualityName (2, 4), "high", "quality 2 name");
	EXPECT_STR_EQ (MenuOpt_QualityName (3, 4), "ultra", "quality 3 name");
	EXPECT_STR_EQ (MenuOpt_QualityName (4, 4), "extreme", "quality 4 name");
	EXPECT_INT_EQ (MenuOpt_StepQuality (3, 1, 4), 4, "step up 3->4 at max=4");
	EXPECT_INT_EQ (MenuOpt_StepQuality (4, 1, 4), 4, "step up 4->4 at max=4");
}

static void Test_EffectiveEffectValue (void)
{
	/* Regression test: disabled Motion Blur / Damage / Liquid must report 0 */
	EXPECT_FLOAT_EQ (MenuOpt_EffectiveEffectValue (0, 0.5f, 1.0f), 0.0f, "disabled effect returns 0");
	EXPECT_FLOAT_EQ (MenuOpt_EffectiveEffectValue (0, 2.0f, 2.0f), 0.0f, "disabled waterdrops returns 0");
	EXPECT_FLOAT_EQ (MenuOpt_EffectiveEffectValue (1, 0.5f, 1.0f), 0.5f, "enabled preserves valid value");
	EXPECT_FLOAT_EQ (MenuOpt_EffectiveEffectValue (1, 1.5f, 1.0f), 1.0f, "enabled clamps above max");
	EXPECT_FLOAT_EQ (MenuOpt_EffectiveEffectValue (1, -0.3f, 1.0f), 0.0f, "enabled clamps negative to 0");
	EXPECT_FLOAT_EQ (MenuOpt_EffectiveEffectValue (1, NAN, 1.0f), 0.0f, "enabled handles NaN cleanly");
}

static void Test_Hrtf (void)
{
	EXPECT_INT_EQ (MenuOpt_StepHrtfMode (0, 1), 1, "hrtf 0 + 1 -> 1");
	EXPECT_INT_EQ (MenuOpt_StepHrtfMode (1, 1), 2, "hrtf 1 + 1 -> 2");
	EXPECT_INT_EQ (MenuOpt_StepHrtfMode (2, 1), 0, "hrtf 2 + 1 -> 0");
	EXPECT_INT_EQ (MenuOpt_StepHrtfMode (0, -1), 2, "hrtf 0 - 1 -> 2");
	EXPECT_INT_EQ (MenuOpt_StepHrtfMode (2, -1), 1, "hrtf 2 - 1 -> 1");

	EXPECT_STR_EQ (MenuOpt_HrtfLabel (0, 0), "off", "hrtf label 0");
	EXPECT_STR_EQ (MenuOpt_HrtfLabel (1, 0), "on", "hrtf label 1");
	EXPECT_STR_EQ (MenuOpt_HrtfLabel (2, 0), "auto (off)", "hrtf label auto inactive");
	EXPECT_STR_EQ (MenuOpt_HrtfLabel (2, 1), "auto (on)", "hrtf label auto active");
}

static void Test_WaterWarpAndCenterprint (void)
{
	EXPECT_INT_EQ (MenuOpt_StepWaterWarp (0, 1), 1, "waterwarp 0->1");
	EXPECT_INT_EQ (MenuOpt_StepWaterWarp (1, 1), 2, "waterwarp 1->2");
	EXPECT_INT_EQ (MenuOpt_StepWaterWarp (2, 1), 0, "waterwarp 2->0");
	EXPECT_INT_EQ (MenuOpt_StepWaterWarp (0, -1), 2, "waterwarp 0->2");
	EXPECT_STR_EQ (MenuOpt_WaterWarpName (0), "off", "waterwarp 0 name");
	EXPECT_STR_EQ (MenuOpt_WaterWarpName (1), "waves", "waterwarp 1 name");
	EXPECT_STR_EQ (MenuOpt_WaterWarpName (2), "fov", "waterwarp 2 name");

	EXPECT_INT_EQ (MenuOpt_StepCenterprintBg (2, 1), 3, "centerprintbg 2->3");
	EXPECT_INT_EQ (MenuOpt_StepCenterprintBg (3, 1), 0, "centerprintbg 3->0");
	EXPECT_INT_EQ (MenuOpt_StepCenterprintBg (0, -1), 3, "centerprintbg 0->3");
	EXPECT_STR_EQ (MenuOpt_CenterprintBgName (0), "off", "centerprintbg 0");
	EXPECT_STR_EQ (MenuOpt_CenterprintBgName (1), "text box", "centerprintbg 1");
	EXPECT_STR_EQ (MenuOpt_CenterprintBgName (2), "menu box", "centerprintbg 2");
	EXPECT_STR_EQ (MenuOpt_CenterprintBgName (3), "menu strip", "centerprintbg 3");
}

static void Test_ParticlesAndSliderFraction (void)
{
	EXPECT_INT_EQ (MenuOpt_ParticlesModeForDependentEnable (0, 1), 2, "r_particles=0 promotes to 2 on enable");
	EXPECT_INT_EQ (MenuOpt_ParticlesModeForDependentEnable (0, 0), 0, "r_particles=0 stays 0 on disable");
	EXPECT_INT_EQ (MenuOpt_ParticlesModeForDependentEnable (1, 1), 1, "r_particles=1 stays 1");
	EXPECT_INT_EQ (MenuOpt_ParticlesModeForDependentEnable (2, 1), 2, "r_particles=2 stays 2");

	EXPECT_FLOAT_EQ (MenuOpt_SliderFraction (0.0f, -3.0f, 3.0f), 0.5f, "exposure 0 is 50% of [-3, 3]");
	EXPECT_FLOAT_EQ (MenuOpt_SliderFraction (-5.0f, -3.0f, 3.0f), 0.0f, "clamps below min");
	EXPECT_FLOAT_EQ (MenuOpt_SliderFraction (5.0f, -3.0f, 3.0f), 1.0f, "clamps above max");
	EXPECT_FLOAT_EQ (MenuOpt_SliderFraction (1.0f, 1.0f, 1.0f), 0.0f, "degenerate range returns 0");
	EXPECT_FLOAT_EQ (MenuOpt_SliderFraction (NAN, 0.0f, 1.0f), 0.0f, "NaN returns 0");
	EXPECT_FLOAT_EQ (MenuOpt_SliderFraction (2.0f, 0.0f, 2.0f), 1.0f, "blood/acid drops default 2.0 is 100%");
}

static void Test_AcousticsAndSpatial (void)
{
	EXPECT_INT_EQ (MenuOpt_StepAcousticsMode (0, 1), 1, "acoustics 0->1");
	EXPECT_INT_EQ (MenuOpt_StepAcousticsMode (1, 1), 2, "acoustics 1->2");
	EXPECT_INT_EQ (MenuOpt_StepAcousticsMode (2, 1), 0, "acoustics 2->0");
	EXPECT_INT_EQ (MenuOpt_StepAcousticsMode (0, -1), 2, "acoustics 0->2");
	EXPECT_STR_EQ (MenuOpt_AcousticsName (0, 0), "unavailable", "acoustics unavailable overrides off");
	EXPECT_STR_EQ (MenuOpt_AcousticsName (2, 0), "unavailable", "acoustics unavailable overrides normal");
	EXPECT_STR_EQ (MenuOpt_AcousticsName (0, 1), "off", "acoustics 0 name");
	EXPECT_STR_EQ (MenuOpt_AcousticsName (1, 1), "subtle", "acoustics 1 name");
	EXPECT_STR_EQ (MenuOpt_AcousticsName (2, 1), "normal", "acoustics 2 name");
	EXPECT_STR_EQ (MenuOpt_AcousticsName (99, 1), "normal", "acoustics clamps high");

	EXPECT_INT_EQ (MenuOpt_StepSpatialMode (0, 1), 1, "spatial 0->1");
	EXPECT_INT_EQ (MenuOpt_StepSpatialMode (1, 1), 2, "spatial 1->2");
	EXPECT_INT_EQ (MenuOpt_StepSpatialMode (2, 1), 0, "spatial 2->0");
	EXPECT_INT_EQ (MenuOpt_StepSpatialMode (0, -1), 2, "spatial 0->2");
	EXPECT_STR_EQ (MenuOpt_SpatialName (0), "off", "spatial 0 name");
	EXPECT_STR_EQ (MenuOpt_SpatialName (1), "neutral", "spatial 1 name");
	EXPECT_STR_EQ (MenuOpt_SpatialName (2), "kemar", "spatial 2 name");
}

int main (void)
{
	Test_HudDetail ();
	Test_QualityLadder ();
	Test_EffectiveEffectValue ();
	Test_Hrtf ();
	Test_WaterWarpAndCenterprint ();
	Test_ParticlesAndSliderFraction ();
	Test_AcousticsAndSpatial ();

	if (test_failures != 0)
	{
		fprintf (stderr, "menu_options_tests: %d failure(s)\n", test_failures);
		return 1;
	}
	printf ("menu_options_tests: 0 failure(s)\n");
	return 0;
}
