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

// qr_gui.cpp -- Dear ImGui bridge for QuakeRay host overlays and dialogs (see qr_gui.h).
//
// The render backend lives here: ImGui draw lists are converted to QrVertex
// arrays and uploaded through qrUploadRasterizedGeometry with the SWAPCHAIN
// render type and a per-draw scissor rect, exactly like the engine's own 2D
// draws. No ImGui Vulkan backend, pipelines or descriptor pools are involved.

#include "qr_gui.h"
#include "cursor.h"

#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_internal.h>

#include <SDL.h>

#include <qray/qray.h>

#include <vector>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <cmath>
#include <cfloat>
#include <algorithm>

namespace
{

QrInstance    g_instance      = 0;
ImGuiContext *g_ctx           = nullptr;
QrMaterial    g_font_material = QR_NO_MATERIAL;
void         *g_font_data     = nullptr;
constexpr int   kOverlayFontSizeCount = 10;
constexpr float kOverlayFontSizes[kOverlayFontSizeCount] = { 10.0f, 12.0f, 14.0f, 16.0f, 18.0f, 20.0f, 22.0f, 24.0f, 26.0f, 28.0f };
ImFont      *g_stats_fonts[kOverlayFontSizeCount] = {};
ImFont      *g_stats_mono_fonts[kOverlayFontSizeCount] = {};

static ImFont *QrGuiAddMonoFont (ImFontAtlas *atlas, float size)
{
	static const char *paths[] = {
		"C:/Windows/Fonts/consola.ttf",
		"C:/Windows/Fonts/lucon.ttf",
		"C:/Windows/Fonts/cour.ttf",
	};

	for (int i = 0; i < (int)(sizeof (paths) / sizeof (paths[0])); i++)
	{
		FILE *probe = fopen (paths[i], "rb");

		if (!probe)
			continue;

		fclose (probe);

		if (ImFont *font = atlas->AddFontFromFileTTF (paths[i], size))
			return font;
	}

	return nullptr;
}
bool         g_ready         = false;
bool         g_frame_open    = false;
bool         g_custom_cursor = false;

SDL_threadID g_main_thread_id = 0;
Uint32       g_window_id = 0;
bool         g_sdl_frame_prepared = false;
bool         g_saw_input_event_since_prepare = false;
bool         g_clear_input_pending = false;

bool         g_has_cached_mouse_pos = false;
float        g_cached_mouse_x = 0.0f;
float        g_cached_mouse_y = 0.0f;

std::string  g_clipboard_read_cache;
bool         g_clipboard_has_cache = false;
std::string  g_clipboard_write_text;
bool         g_clipboard_write_pending = false;
bool         g_clipboard_synced_for_input = false;

SDL_Rect     g_ime_rect = { 0, 0, 0, 0 };
bool         g_ime_rect_pending = false;

int          g_fb_x = 0, g_fb_y = 0, g_fb_w = 0, g_fb_h = 0, g_drawable_h = 0;

float  g_canvas_x = 0.0f;
float  g_canvas_y = 0.0f;
int    g_disabled_depth = 0;
char   g_combo_filter[128] = "";

constexpr float kLabelWidth      = 174.0f;
constexpr float kResetButtonSize = 24.0f;
constexpr float kPi              = 3.14159265358979323846f;

void ResetOverlayState (void);

void RefreshClipboardReadCache (void)
{
	if (SDL_ThreadID () != g_main_thread_id)
		return;

	if (SDL_HasClipboardText ())
	{
		char *clip = SDL_GetClipboardText ();
		if (clip)
		{
			g_clipboard_read_cache = clip;
			g_clipboard_has_cache = true;
			SDL_free (clip);
			return;
		}
	}

	g_clipboard_read_cache.clear ();
	g_clipboard_has_cache = false;
}

void FlushDeferredPlatformRequests (void)
{
	if (SDL_ThreadID () != g_main_thread_id)
		return;

	if (g_clipboard_write_pending)
	{
		SDL_SetClipboardText (g_clipboard_write_text.c_str ());
		g_clipboard_write_pending = false;
	}

	if (g_ime_rect_pending)
	{
		SDL_SetTextInputRect (&g_ime_rect);
		g_ime_rect_pending = false;
	}
}

const char *QrGuiGetClipboardText (ImGuiContext *)
{
	return g_clipboard_has_cache ? g_clipboard_read_cache.c_str () : nullptr;
}

void QrGuiSetClipboardText (ImGuiContext *, const char *text)
{
	g_clipboard_write_text = text ? text : "";
	g_clipboard_write_pending = true;
	g_clipboard_read_cache = g_clipboard_write_text;
	g_clipboard_has_cache = true;
}

void QrGuiSetImeData (ImGuiContext *, ImGuiViewport *, ImGuiPlatformImeData *data)
{
	if (!data || !data->WantVisible)
		return;

	g_ime_rect.x = (int)data->InputPos.x;
	g_ime_rect.y = (int)data->InputPos.y;
	g_ime_rect.w = 1;
	g_ime_rect.h = (int)data->InputLineHeight;
	g_ime_rect_pending = true;
}

void ClearInputStateNow (void)
{
	// Release any tracked mouse button bits in the SDL2 backend (purely in-memory;
	// makes no SDL API calls) before wiping ImGui's event queue and input state.
	if (g_window_id != 0)
	{
		static const Uint8 kButtons[] = {
			SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT, SDL_BUTTON_MIDDLE, SDL_BUTTON_X1, SDL_BUTTON_X2,
		};
		SDL_Event up;
		up.button = {};
		up.button.type = SDL_MOUSEBUTTONUP;
		up.button.windowID = g_window_id;
		up.button.state = SDL_RELEASED;
		for (Uint8 btn : kButtons)
		{
			up.button.button = btn;
			ImGui_ImplSDL2_ProcessEvent (&up);
		}
	}

	ImGuiIO &io = ImGui::GetIO ();
	io.ClearEventsQueue ();
	io.ClearInputKeys ();
	io.ClearInputMouse ();

	g_has_cached_mouse_pos = false;
	g_cached_mouse_x = 0.0f;
	g_cached_mouse_y = 0.0f;
	g_saw_input_event_since_prepare = false;
}

std::vector<QrVertex> g_verts;
std::vector<uint32_t> g_indices;

float ClampF (float v, float mn, float mx)
{
	return v < mn ? mn : (v > mx ? mx : v);
}

ImU32 PackedColorToU32 (uint32_t argb)
{
	return IM_COL32 ((argb >> 0) & 0xFF, (argb >> 8) & 0xFF, (argb >> 16) & 0xFF, (argb >> 24) & 0xFF);
}

void ItemTooltip (const char *text)
{
	if (text && *text)
		ImGui::SetItemTooltip ("%s", text);
}

float RowWidth (float extra)
{
	const ImGuiStyle &style = ImGui::GetStyle ();
	const float       width = ImGui::GetContentRegionAvail ().x - kResetButtonSize - style.ItemSpacing.x - extra;

	return width > 24.0f ? width : 24.0f;
}

void LabelColumn (const char *label, const char *tooltip)
{
	ImGui::AlignTextToFramePadding ();
	ImGui::TextUnformatted (label);
	ItemTooltip (tooltip);
	ImGui::SameLine (kLabelWidth);
}

void WidgetId (char *out, size_t outsize, const char *label)
{
	std::snprintf (out, outsize, "##%s", label);
}

bool QRGuiTextHas (const char *haystack, const char *needle)
{
	if (!needle || !needle[0])
		return true;
	if (!haystack)
		return false;

	for (; *haystack; haystack++)
	{
		const char *h = haystack;
		const char *n = needle;

		while (*h && *n &&
		       ((*h >= 'A' && *h <= 'Z') ? *h + 32 : *h) == ((*n >= 'A' && *n <= 'Z') ? *n + 32 : *n))
		{
			h++;
			n++;
		}

		if (!*n)
			return true;
	}

	return false;
}

void ApplyStyle (void)
{
	ImGui::StyleColorsDark ();

	ImGuiStyle &s = ImGui::GetStyle ();

	s.WindowRounding    = 0.0f;
	s.ChildRounding     = 6.0f;
	s.FrameRounding     = 5.0f;
	s.GrabRounding      = 5.0f;
	s.PopupRounding     = 6.0f;
	s.ScrollbarRounding = 6.0f;
	s.TabRounding       = 5.0f;
	s.WindowBorderSize  = 1.0f;
	s.FramePadding      = ImVec2 (9.0f, 5.0f);
	s.ItemSpacing       = ImVec2 (9.0f, 7.0f);
	s.ItemInnerSpacing  = ImVec2 (7.0f, 5.0f);
	s.WindowPadding     = ImVec2 (14.0f, 12.0f);
	s.ScrollbarSize     = 14.0f;
	s.GrabMinSize       = 10.0f;

	// A parameter's hint appears after a second of hovering, like every other
	// tooltip of the panel (the disabled ones included: a locked roughness still
	// says why it is locked).
	s.HoverDelayNormal          = 1.0f;
	s.HoverFlagsForTooltipMouse = ImGuiHoveredFlags_Stationary | ImGuiHoveredFlags_DelayNormal |
	                              ImGuiHoveredFlags_AllowWhenDisabled;

	const ImVec4 accent = ImVec4 (0.26f, 0.59f, 0.98f, 1.00f);

	s.Colors[ImGuiCol_WindowBg]             = ImVec4 (0.075f, 0.082f, 0.100f, 0.97f);
	s.Colors[ImGuiCol_ChildBg]              = ImVec4 (0.055f, 0.060f, 0.075f, 0.85f);
	s.Colors[ImGuiCol_PopupBg]              = ImVec4 (0.090f, 0.095f, 0.115f, 0.98f);
	s.Colors[ImGuiCol_Border]               = ImVec4 (0.240f, 0.260f, 0.310f, 1.00f);
	s.Colors[ImGuiCol_FrameBg]              = ImVec4 (0.160f, 0.170f, 0.210f, 1.00f);
	s.Colors[ImGuiCol_FrameBgHovered]       = ImVec4 (0.220f, 0.240f, 0.290f, 1.00f);
	s.Colors[ImGuiCol_FrameBgActive]        = ImVec4 (0.260f, 0.280f, 0.340f, 1.00f);
	s.Colors[ImGuiCol_Button]               = ImVec4 (0.190f, 0.210f, 0.260f, 1.00f);
	s.Colors[ImGuiCol_ButtonHovered]        = ImVec4 (0.270f, 0.300f, 0.370f, 1.00f);
	s.Colors[ImGuiCol_ButtonActive]         = accent;
	s.Colors[ImGuiCol_Header]               = ImVec4 (0.200f, 0.240f, 0.310f, 1.00f);
	s.Colors[ImGuiCol_HeaderHovered]        = ImVec4 (0.260f, 0.310f, 0.400f, 1.00f);
	s.Colors[ImGuiCol_HeaderActive]         = ImVec4 (0.300f, 0.360f, 0.460f, 1.00f);
	s.Colors[ImGuiCol_SliderGrab]           = accent;
	s.Colors[ImGuiCol_SliderGrabActive]     = ImVec4 (0.420f, 0.700f, 1.000f, 1.00f);
	s.Colors[ImGuiCol_CheckMark]            = accent;
	s.Colors[ImGuiCol_Separator]            = ImVec4 (0.240f, 0.260f, 0.310f, 1.00f);
	s.Colors[ImGuiCol_Text]                 = ImVec4 (0.900f, 0.920f, 0.950f, 1.00f);
	s.Colors[ImGuiCol_TextDisabled]         = ImVec4 (0.500f, 0.520f, 0.570f, 1.00f);
	s.Colors[ImGuiCol_ScrollbarBg]          = ImVec4 (0.060f, 0.065f, 0.080f, 1.00f);
	s.Colors[ImGuiCol_ScrollbarGrab]        = ImVec4 (0.300f, 0.330f, 0.390f, 1.00f);
	s.Colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4 (0.380f, 0.420f, 0.500f, 1.00f);
	s.Colors[ImGuiCol_ScrollbarGrabActive]  = accent;
	s.Colors[ImGuiCol_TitleBg]              = ImVec4 (0.100f, 0.110f, 0.140f, 1.00f);
}

void UploadDrawData (void)
{
	ImDrawData *dd = ImGui::GetDrawData ();

	if (!dd || dd->CmdListsCount == 0 || dd->DisplaySize.x <= 0.0f || dd->DisplaySize.y <= 0.0f)
		return;

	const float W = dd->DisplaySize.x;
	const float H = dd->DisplaySize.y;

	// The same ortho as the engine's 2D canvas: (0,0) top-left, Y down.
	float m[16] = {};
	m[0]  = 2.0f / W;
	m[5]  = 2.0f / H;
	m[10] = -1.0f;
	m[12] = -1.0f;
	m[13] = -1.0f;
	m[15] = 1.0f;

	// Vulkan viewport keeps the Y flip; the scissor is top-left in both.
	QrViewport vp = {};
	vp.x        = (float)g_fb_x;
	vp.y        = (float)(g_drawable_h - (g_fb_y + g_fb_h));
	vp.width    = (float)g_fb_w;
	vp.height   = (float)g_fb_h;
	vp.minDepth = 0.0f;
	vp.maxDepth = 1.0f;

	const int area_x0 = g_fb_x;
	const int area_y0 = g_drawable_h - (g_fb_y + g_fb_h);
	const int area_x1 = area_x0 + g_fb_w;
	const int area_y1 = area_y0 + g_fb_h;

	const QrTransform identity = [] {
		QrTransform t = {};
		t.matrix[0][0] = t.matrix[1][1] = t.matrix[2][2] = 1.0f;
		return t;
	} ();

	for (int n = 0; n < dd->CmdListsCount; n++)
	{
		const ImDrawList *dl = dd->CmdLists[n];

		g_verts.resize ((size_t)dl->VtxBuffer.Size);
		for (int i = 0; i < dl->VtxBuffer.Size; i++)
		{
			const ImDrawVert &v = dl->VtxBuffer[i];
			QrVertex         &rv = g_verts[(size_t)i];

			rv = QrVertex ();
			rv.position[0] = v.pos.x;
			rv.position[1] = v.pos.y;
			rv.position[2] = 0.0f;
			rv.normal[2]   = 1.0f;
			rv.texCoord[0] = v.uv.x;
			rv.texCoord[1] = v.uv.y;
			rv.packedColor = v.col;
		}

		for (const ImDrawCmd &cmd : dl->CmdBuffer)
		{
			if (cmd.UserCallback != nullptr || cmd.ElemCount == 0)
				continue;

			// the clip rect in display coordinates -> a scissor in the drawable
			float cx0 = ClampF ((float)cmd.ClipRect.x, 0.0f, W);
			float cy0 = ClampF ((float)cmd.ClipRect.y, 0.0f, H);
			float cx1 = ClampF ((float)cmd.ClipRect.z, 0.0f, W);
			float cy1 = ClampF ((float)cmd.ClipRect.w, 0.0f, H);
			if (!(cx1 > cx0) || !(cy1 > cy0))
				continue;

			int x0 = area_x0 + (int)floorf (cx0);
			int y0 = area_y0 + (int)floorf (cy0);
			int x1 = area_x0 + (int)ceilf (cx1);
			int y1 = area_y0 + (int)ceilf (cy1);

			if (x0 < area_x0) x0 = area_x0;
			if (y0 < area_y0) y0 = area_y0;
			if (x0 < 0) x0 = 0;
			if (y0 < 0) y0 = 0;
			if (x1 > area_x1) x1 = area_x1;
			if (y1 > area_y1) y1 = area_y1;
			if (x1 <= x0 || y1 <= y0)
				continue;

			g_indices.resize (cmd.ElemCount);
			unsigned minv = UINT_MAX, maxv = 0;
			const ImDrawIdx *src = dl->IdxBuffer.Data + cmd.IdxOffset;
			for (unsigned i = 0; i < cmd.ElemCount; i++)
			{
				unsigned idx = (unsigned)src[i];
				g_indices[i] = idx;
				if (idx < minv)
					minv = idx;
				if (idx > maxv)
					maxv = idx;
			}
			if (minv == UINT_MAX)
				continue;
			for (unsigned i = 0; i < cmd.ElemCount; i++)
				g_indices[i] -= minv;

			QrRasterizedGeometryUploadInfo info = {};
			info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
			info.vertexCount = maxv - minv + 1;
			info.pVertices = g_verts.data () + cmd.VtxOffset + minv;
			info.indexCount = cmd.ElemCount;
			info.pIndices = g_indices.data ();
			info.transform = identity;
			info.color.data[0] = info.color.data[1] = info.color.data[2] = info.color.data[3] = 1.0f;
			info.material = (QrMaterial)(uintptr_t)cmd.GetTexID ();
			info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
			info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
			info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
			info.scissor = { x0, y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) };

			qrUploadRasterizedGeometry (g_instance, &info, m, &vp);
		}
	}
}

void DrawMouseCursor (void)
{
	if (!g_custom_cursor)
		return;

	ImGuiIO &io = ImGui::GetIO ();
	int64_t  texture = QR_NO_MATERIAL;
	int      size = 0, hotX = 0, hotY = 0;

	if (!Cursor_GetGuiCursor (&texture, &size, &hotX, &hotY))
	{
		io.MouseDrawCursor = true;
		return;
	}

	io.MouseDrawCursor = false;
	if (!ImGui::IsMousePosValid (&io.MousePos))
		return;

	const ImVec2 pos (io.MousePos.x - (float)hotX, io.MousePos.y - (float)hotY);
	ImGui::GetForegroundDrawList ()->AddImage ((ImTextureID)(uintptr_t)texture, pos, ImVec2 (pos.x + (float)size, pos.y + (float)size));
}

} // namespace

void QR_GUI_Init (void *sdl_window, void *qr_instance, void *font_data, int font_size)
{
	if (g_ready || sdl_window == NULL || qr_instance == NULL)
	{
		free (font_data);
		return;
	}

	IMGUI_CHECKVERSION ();
	g_ctx = ImGui::CreateContext ();

	ImGuiIO &io = ImGui::GetIO ();
	io.IniFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
	io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

	ApplyStyle ();

	if (!ImGui_ImplSDL2_InitForOther ((SDL_Window *)sdl_window))
	{
		fprintf (stderr, "qr gui: SDL2 backend init failed\n");
		free (font_data);
		ImGui::DestroyContext (g_ctx); // the context is created before the backend
		g_ctx = nullptr;
		return;
	}

	g_main_thread_id = SDL_ThreadID ();
	g_window_id = SDL_GetWindowID ((SDL_Window *)sdl_window);
	g_sdl_frame_prepared = false;
	g_saw_input_event_since_prepare = false;
	g_clear_input_pending = false;
	g_has_cached_mouse_pos = false;
	g_cached_mouse_x = 0.0f;
	g_cached_mouse_y = 0.0f;

	// Disable SDL2 gamepad polling inside ImGui_ImplSDL2_NewFrame and route all
	// platform callbacks through main-thread-deferred caches so SCR_DrawGUI on
	// a worker thread never invokes main-thread-only SDL2 APIs.
	ImGui_ImplSDL2_SetGamepadMode (ImGui_ImplSDL2_GamepadMode_Manual, nullptr, 0);

	ImGuiPlatformIO &platform_io = ImGui::GetPlatformIO ();
	platform_io.Platform_GetClipboardTextFn = QrGuiGetClipboardText;
	platform_io.Platform_SetClipboardTextFn = QrGuiSetClipboardText;
	platform_io.Platform_ClipboardUserData = nullptr;
	platform_io.Platform_SetImeDataFn = QrGuiSetImeData;
	platform_io.Platform_OpenInShellFn = nullptr;

	for (int i = 0; i < kOverlayFontSizeCount; i++)
	{
		g_stats_fonts[i] = nullptr;
		g_stats_mono_fonts[i] = nullptr;
	}
	g_font_data = nullptr;

	const bool had_font_input = (font_data != nullptr && font_size > 0);
	const bool prev_error_assert = io.ConfigErrorRecoveryEnableAssert;
	const bool prev_error_tooltip = io.ConfigErrorRecoveryEnableTooltip;
	io.ConfigErrorRecoveryEnableAssert = false;
	io.ConfigErrorRecoveryEnableTooltip = false;

	ImFont *font = nullptr;
	if (font_data && font_size > 100)
	{
		ImFontConfig font_config;
		font_config.FontDataOwnedByAtlas = false;

		font = io.Fonts->AddFontFromMemoryTTF (font_data, font_size, 19.0f, &font_config);
		if (font)
		{
			g_font_data = font_data;
			for (int i = 0; i < kOverlayFontSizeCount; i++)
				g_stats_fonts[i] = io.Fonts->AddFontFromMemoryTTF (g_font_data, font_size, kOverlayFontSizes[i], &font_config);
		}
		else
		{
			free (font_data);
			font_data = nullptr;
		}
	}
	else if (font_data)
	{
		free (font_data);
		font_data = nullptr;
	}

	if (!font)
	{
		ImFontConfig cfg;
		cfg.SizePixels = 19.0f;
		font = io.Fonts->AddFontDefault (&cfg);
		if (had_font_input)
			fprintf (stderr, "qr gui: cannot load the font, using the default font\n");
	}
	io.FontDefault = font;

	for (int i = 0; i < kOverlayFontSizeCount; i++)
		g_stats_mono_fonts[i] = QrGuiAddMonoFont (io.Fonts, kOverlayFontSizes[i]);

	io.ConfigErrorRecoveryEnableAssert = prev_error_assert;
	io.ConfigErrorRecoveryEnableTooltip = prev_error_tooltip;

	g_instance = (QrInstance)qr_instance;

	// The legacy atlas path: one texture, one material, no ImTextureData flow.
	unsigned char *pixels = nullptr;
	int            w = 0, h = 0;
	io.Fonts->GetTexDataAsRGBA32 (&pixels, &w, &h, nullptr);

	if (pixels && w > 0 && h > 0)
	{
		QrMaterialCreateInfo info = {};
		info.flags = 0;
		info.size = { (uint32_t)w, (uint32_t)h };
		info.textures.pDataAlbedoAlpha = pixels;
		info.pRelativePath = nullptr;
		info.filter = QR_SAMPLER_FILTER_LINEAR;
		info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

		QrResult r = qrCreateMaterial (g_instance, &info, &g_font_material);
		if (r != QR_SUCCESS)
		{
			fprintf (stderr, "qr gui: font atlas material creation failed (%d)\n", (int)r);
			g_font_material = QR_NO_MATERIAL;
		}
		io.Fonts->SetTexID ((ImTextureID)(uintptr_t)g_font_material);
	}

	g_ready = true;
}

int QR_GUI_Ready (void)
{
	return g_ready ? 1 : 0;
}

void QR_GUI_Shutdown (void)
{
	if (!g_ready)
		return;

	FlushDeferredPlatformRequests ();

	// the font atlas is the bridge's own material and outlives the context
	if (g_font_material != QR_NO_MATERIAL && g_instance)
	{
		qrDestroyMaterial (g_instance, g_font_material);
		g_font_material = QR_NO_MATERIAL;
	}

	ImGui_ImplSDL2_Shutdown ();
	ImGui::DestroyContext (g_ctx);
	g_ctx = nullptr;

	free (g_font_data);
	g_font_data = nullptr;

	for (int i = 0; i < kOverlayFontSizeCount; i++)
	{
		g_stats_fonts[i] = nullptr;
		g_stats_mono_fonts[i] = nullptr;
	}

	g_instance = 0;
	g_ready = false;
	g_frame_open = false;
	g_custom_cursor = false;
	g_main_thread_id = 0;
	g_window_id = 0;
	g_sdl_frame_prepared = false;
	g_saw_input_event_since_prepare = false;
	g_clear_input_pending = false;
	g_has_cached_mouse_pos = false;
	g_cached_mouse_x = 0.0f;
	g_cached_mouse_y = 0.0f;

	g_clipboard_read_cache.clear ();
	g_clipboard_has_cache = false;
	g_clipboard_write_text.clear ();
	g_clipboard_write_pending = false;
	g_clipboard_synced_for_input = false;
	g_ime_rect = { 0, 0, 0, 0 };
	g_ime_rect_pending = false;

	g_fb_x = g_fb_y = g_fb_w = g_fb_h = g_drawable_h = 0;
	g_canvas_x = 0.0f;
	g_canvas_y = 0.0f;
	g_disabled_depth = 0;
	g_combo_filter[0] = '\0';

	g_verts.clear ();
	g_indices.clear ();
	ResetOverlayState ();
}

void QR_GUI_PrepareMainThreadFrame (float dt)
{
	if (!g_ready || g_frame_open || SDL_ThreadID () != g_main_thread_id)
		return;

	FlushDeferredPlatformRequests ();

	if (g_clear_input_pending)
	{
		g_clear_input_pending = false;
		ClearInputStateNow ();
	}

	ImGuiIO &io = ImGui::GetIO ();
	if (io.WantTextInput)
	{
		if (!g_clipboard_synced_for_input)
		{
			RefreshClipboardReadCache ();
			g_clipboard_synced_for_input = true;
		}
	}
	else
	{
		g_clipboard_synced_for_input = false;
	}

	// If the previous frame prepared SDL state without starting an ImGui frame
	// and no user events arrived since then, discard any fallback mouse-pos
	// events added by ImGui_ImplSDL2_NewFrame so InputEventsQueue cannot grow
	// unboundedly during normal non-GUI gameplay.
	if (g_sdl_frame_prepared && !g_saw_input_event_since_prepare)
	{
		if (ImGuiContext *ctx = ImGui::GetCurrentContext ())
			ctx->InputEventsQueue.resize (0);
	}

	ImGui_ImplSDL2_NewFrame ();
	io.DeltaTime = dt > 0.0f ? dt : (1.0f / 60.0f);
	g_sdl_frame_prepared = true;
	g_saw_input_event_since_prepare = false;
}

int QR_GUI_BeginFrame (unsigned int frame_id, float dt, int x, int y, int width, int height, int drawable_height)
{
	(void)frame_id;

	if (!g_ready || g_frame_open)
		return 0;

	g_fb_x = x;
	g_fb_y = y;
	g_fb_w = width;
	g_fb_h = height;
	g_drawable_h = drawable_height;

	// Single-threaded / headless callers that skip QR_GUI_PrepareMainThreadFrame
	// still run SDL2 frame prep when on the main thread; worker threads never
	// touch SDL2 platform APIs.
	if (!g_sdl_frame_prepared && SDL_ThreadID () == g_main_thread_id)
	{
		FlushDeferredPlatformRequests ();
		if (g_clear_input_pending)
		{
			g_clear_input_pending = false;
			ClearInputStateNow ();
		}
		ImGui_ImplSDL2_NewFrame ();
	}
	g_sdl_frame_prepared = false;

	ImGuiIO &io = ImGui::GetIO ();
	io.DisplaySize = ImVec2 ((float)width, (float)height);
	io.DisplayFramebufferScale = ImVec2 (1.0f, 1.0f);
	io.DeltaTime = dt > 0.0f ? dt : (1.0f / 60.0f);

	ImGui::NewFrame ();
	g_frame_open = true;
	return 1;
}

void QR_GUI_EndFrame (void)
{
	if (!g_frame_open)
		return;

	DrawMouseCursor ();

	ImGui::Render ();
	g_frame_open = false;

	UploadDrawData ();
}

int QR_GUI_ProcessEvent (const void *sdl_event)
{
	if (!g_ready || sdl_event == NULL)
		return 0;

	const SDL_Event *e = (const SDL_Event *)sdl_event;

	if (SDL_ThreadID () == g_main_thread_id)
	{
		if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
		{
			FlushDeferredPlatformRequests ();
			RefreshClipboardReadCache ();
		}
		else if (e->type == SDL_KEYDOWN)
		{
			const Uint16 mod = e->key.keysym.mod;
			const bool   paste_shortcut =
			    ((mod & (KMOD_CTRL | KMOD_GUI)) != 0 && e->key.keysym.sym == SDLK_v) ||
			    ((mod & KMOD_SHIFT) != 0 && e->key.keysym.sym == SDLK_INSERT);
			if (paste_shortcut)
			{
				FlushDeferredPlatformRequests ();
				RefreshClipboardReadCache ();
			}
		}
	}

	switch (e->type)
	{
	case SDL_MOUSEMOTION:
		g_cached_mouse_x = (float)e->motion.x;
		g_cached_mouse_y = (float)e->motion.y;
		g_has_cached_mouse_pos = true;
		break;
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
		g_cached_mouse_x = (float)e->button.x;
		g_cached_mouse_y = (float)e->button.y;
		g_has_cached_mouse_pos = true;
		break;
	case SDL_WINDOWEVENT:
		if (e->window.event == SDL_WINDOWEVENT_LEAVE || e->window.event == SDL_WINDOWEVENT_FOCUS_LOST)
			g_has_cached_mouse_pos = false;
		break;
	default:
		break;
	}

	ImGui_ImplSDL2_ProcessEvent (e);
	g_saw_input_event_since_prepare = true;

	switch (e->type)
	{
	case SDL_MOUSEMOTION:
	case SDL_MOUSEBUTTONDOWN:
	case SDL_MOUSEBUTTONUP:
	case SDL_MOUSEWHEEL:
	case SDL_TEXTINPUT:
	case SDL_TEXTEDITING:
	case SDL_KEYDOWN:
	case SDL_KEYUP:
		return 1;
	default:
		return 0;
	}
}

void QR_GUI_ClearInputState (void)
{
	if (!g_ready)
		return;

	if (g_frame_open || SDL_ThreadID () != g_main_thread_id)
	{
		g_clear_input_pending = true;
		return;
	}

	g_clear_input_pending = false;
	ClearInputStateNow ();
}

int QR_GUI_WantsKeyboard (void)
{
	if (!g_ready)
		return 0;
	return ImGui::GetIO ().WantTextInput ? 1 : 0;
}

void QR_GUI_SetMouseCursor (int enable)
{
	if (!g_ready)
		return;
	g_custom_cursor = enable != 0;
	ImGui::GetIO ().MouseDrawCursor = false;
}

void QR_GUI_BeginPanel (const char *id, int x, int y, int width, int height)
{
	ImGui::SetNextWindowPos (ImVec2 ((float)x, (float)y));
	ImGui::SetNextWindowSize (ImVec2 ((float)width, (float)height));

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
	                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
	                         ImGuiWindowFlags_NoSavedSettings;

	ImGui::Begin (id, nullptr, flags);
}

void QR_GUI_EndPanel (void)
{
	ImGui::End ();
}

void QR_GUI_Backdrop (float alpha)
{
	if (!g_ready)
		return;

	if (alpha < 0.0f)
		alpha = 0.0f;
	else if (alpha > 1.0f)
		alpha = 1.0f;

	ImGuiIO &io = ImGui::GetIO ();

	ImGui::GetBackgroundDrawList ()->AddRectFilled (ImVec2 (0.0f, 0.0f), io.DisplaySize, IM_COL32 (0, 0, 0, (int)(alpha * 255.0f)));
}

int QR_GUI_BeginDialog (const char *title, float width)
{
	const ImVec2 center (ImGui::GetIO ().DisplaySize.x * 0.5f, ImGui::GetIO ().DisplaySize.y * 0.5f);

	ImGui::SetNextWindowPos (center, ImGuiCond_Always, ImVec2 (0.5f, 0.5f));
	ImGui::SetNextWindowSize (ImVec2 (width, 0.0f), ImGuiCond_Always);

	ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
	                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;

	return ImGui::Begin (title, nullptr, flags) ? 1 : 0;
}

void QR_GUI_EndDialog (void)
{
	ImGui::End ();
}

int QR_GUI_Canvas (const char *id, float width, float height, float *out_x, float *out_y)
{
	const ImVec2 origin = ImGui::GetCursorScreenPos ();
	int          result = 0;

	ImGui::InvisibleButton (id, ImVec2 (width, height));
	if (ImGui::IsItemActive ())
		result |= 2;
	if (ImGui::IsItemHovered ())
		result |= 4;

	g_canvas_x = origin.x;
	g_canvas_y = origin.y;

	if (out_x)
		*out_x = origin.x;
	if (out_y)
		*out_y = origin.y;

	return result;
}

void QR_GUI_CanvasLine (float x0, float y0, float x1, float y1, uint32_t argb, float thickness)
{
	ImGui::GetWindowDrawList ()->AddLine (ImVec2 (g_canvas_x + x0, g_canvas_y + y0), ImVec2 (g_canvas_x + x1, g_canvas_y + y1), PackedColorToU32 (argb),
	                                      thickness > 0.0f ? thickness : 1.0f);
}

void QR_GUI_CanvasRect (float x0, float y0, float x1, float y1, uint32_t argb)
{
	ImGui::GetWindowDrawList ()->AddRectFilled (ImVec2 (g_canvas_x + x0, g_canvas_y + y0), ImVec2 (g_canvas_x + x1, g_canvas_y + y1), PackedColorToU32 (argb));
}

void QR_GUI_CanvasCircle (float cx, float cy, float radius, uint32_t argb, float thickness, int filled)
{
	ImDrawList *dl = ImGui::GetWindowDrawList ();
	const ImVec2 c (g_canvas_x + cx, g_canvas_y + cy);

	if (filled)
		dl->AddCircleFilled (c, radius, PackedColorToU32 (argb));
	else
		dl->AddCircle (c, radius, PackedColorToU32 (argb), 0, thickness > 0.0f ? thickness : 1.0f);
}

void QR_GUI_CanvasText (float x, float y, uint32_t argb, const char *text)
{
	ImGui::GetWindowDrawList ()->AddText (ImVec2 (g_canvas_x + x, g_canvas_y + y), PackedColorToU32 (argb), text ? text : "");
}

void QR_GUI_BeginScroll (void)
{
	ImGui::BeginChild ("##qr_scroll", ImVec2 (0.0f, 0.0f), ImGuiChildFlags_None,
	                   ImGuiWindowFlags_NoSavedSettings);
}

void QR_GUI_EndScroll (void)
{
	ImGui::EndChild ();
}

void QR_GUI_LabelDim (const char *text)
{
	ImGui::TextDisabled ("%s", text);
}

void QR_GUI_LabelRight (const char *text)
{
	const char *label = text ? text : "";
	float       avail, width;

	ImGui::SameLine ();
	avail = ImGui::GetContentRegionAvail ().x;
	width = ImGui::CalcTextSize (label).x;
	if (width < avail)
		ImGui::SetCursorPosX (ImGui::GetCursorPosX () + avail - width);
	ImGui::TextDisabled ("%s", label);
}

void QR_GUI_Separator (void)
{
	ImGui::Separator ();
}

void QR_GUI_SectionHeader (const char *label)
{
	QR_GUI_Separator ();
	QR_GUI_SectionTitle (label);
}

void QR_GUI_SectionTitle (const char *label)
{
	const ImVec2 pos = ImGui::GetCursorScreenPos ();
	const float  avail = ImGui::GetContentRegionAvail ().x;
	const ImVec2 size = ImGui::CalcTextSize (label);
	const float  x = (avail - size.x) * 0.5f;
	const ImU32  col = ImGui::GetColorU32 (ImGuiCol_Text);
	ImDrawList  *dl = ImGui::GetWindowDrawList ();

	ImGui::Dummy (ImVec2 (avail, size.y));

	dl->AddText (ImVec2 (pos.x + x - 0.6f, pos.y), col, label);
	dl->AddText (ImVec2 (pos.x + x + 0.6f, pos.y), col, label);
	dl->AddText (ImVec2 (pos.x + x, pos.y - 0.6f), col, label);
	dl->AddText (ImVec2 (pos.x + x, pos.y + 0.6f), col, label);
	dl->AddText (ImVec2 (pos.x + x, pos.y), col, label);
}

void QR_GUI_Spacing (void)
{
	ImGui::Spacing ();
}

void QR_GUI_SameLine (void)
{
	ImGui::SameLine ();
}

void QR_GUI_Tooltip (const char *text)
{
	ImGui::SetItemTooltip ("%s", text);
}

void QR_GUI_PushWindowPadding (float x, float y)
{
	ImGui::PushStyleVar (ImGuiStyleVar_WindowPadding, ImVec2 (x, y));
}

void QR_GUI_PopWindowPadding (void)
{
	ImGui::PopStyleVar ();
}

float QR_GUI_TextWidth (const char *text)
{
	return ImGui::CalcTextSize (text ? text : "").x;
}

int QR_GUI_CtrlDown (void)
{
	if (!g_ready)
		return 0;
	return ImGui::GetIO ().KeyCtrl ? 1 : 0;
}

int QR_GUI_Button (const char *label)
{
	return ImGui::Button (label) ? 1 : 0;
}

int QR_GUI_Checkbox (const char *label, int *value, const char *tooltip)
{
	bool v = *value != 0;
	bool changed;

	changed = ImGui::Checkbox (label, &v);
	ItemTooltip (tooltip);
	if (changed)
		*value = v ? 1 : 0;
	return changed ? 1 : 0;
}

int QR_GUI_SliderFloatFmt (const char *label, float *value, float min, float max, const char *format, const char *tooltip)
{
	char id[192];
	WidgetId (id, sizeof (id), label);

	LabelColumn (label, tooltip);
	ImGui::SetNextItemWidth (RowWidth (0.0f));
	bool changed = ImGui::SliderFloat (id, value, min, max, format, ImGuiSliderFlags_AlwaysClamp);
	if (tooltip && *tooltip)
		ImGui::SetItemTooltip ("%s\nCtrl+click to type a value", tooltip);
	else
		ImGui::SetItemTooltip ("Ctrl+click to type a value");
	return changed ? 1 : 0;
}

int QR_GUI_Combo (const char *label, int *value, const char *const *items, int count, const char *tooltip)
{
	char id[192];
	WidgetId (id, sizeof (id), label);

	LabelColumn (label, tooltip);
	ImGui::SetNextItemWidth (RowWidth (0.0f));
	int changed = ImGui::Combo (id, value, items, count) ? 1 : 0;
	ItemTooltip (tooltip);
	return changed;
}

int QR_GUI_ComboFiltered (const char *label, int *value, const char *const *items, int count, const char *tooltip)
{
	char id[192];
	int  changed = 0;

	if (count <= 0)
	{
		LabelColumn (label, tooltip);
		ImGui::TextDisabled ("-");
		return 0;
	}

	WidgetId (id, sizeof (id), label);
	LabelColumn (label, tooltip);
	ImGui::SetNextItemWidth (RowWidth (0.0f));

	if (ImGui::BeginCombo (id, (*value >= 0 && *value < count) ? items[*value] : ""))
	{
		if (ImGui::IsWindowAppearing ())
		{
			g_combo_filter[0] = '\0';
			ImGui::SetKeyboardFocusHere ();
		}

		ImGui::SetNextItemWidth (ImGui::GetContentRegionAvail ().x);
		const bool enter = ImGui::InputTextWithHint ("##filter", "search...", g_combo_filter, sizeof (g_combo_filter),
		                                             ImGuiInputTextFlags_EnterReturnsTrue);

		int shown = 0;
		int single = -1;

		for (int i = 0; i < count; i++)
		{
			if (!QRGuiTextHas (items[i], g_combo_filter))
				continue;

			ImGui::PushID (i);

			if (ImGui::Selectable (items[i], i == *value))
			{
				*value = i;
				changed = 1;
			}

			ImGui::PopID ();
			shown++;
			single = i;
		}

		if (enter && shown == 1)
		{
			*value = single;
			changed = 1;
			ImGui::CloseCurrentPopup ();
		}

		if (shown == 0)
			ImGui::TextDisabled ("no match");

		ImGui::EndCombo ();
	}

	ItemTooltip (tooltip);

	return changed;
}

int QR_GUI_ResetButton (const char *label, int enabled)
{
	char id[192];
	std::snprintf (id, sizeof (id), "##reset_%s", label);

	const ImVec2 prev_max = ImGui::GetItemRectMax ();
	const float  after    = (prev_max.x - ImGui::GetWindowPos ().x) + ImGui::GetStyle ().ItemSpacing.x;
	const float  right    = ImGui::GetWindowContentRegionMax ().x - kResetButtonSize;
	const float  x        = right > after ? right : after;

	ImGui::SameLine (x);
	ImGui::SetCursorPosY (ImGui::GetCursorPosY () +
	                      (ImGui::GetFrameHeight () - kResetButtonSize) * 0.5f);

	if (!enabled)
		ImGui::BeginDisabled ();

	ImGui::PushStyleColor (ImGuiCol_Button, ImVec4 (0.16f, 0.17f, 0.21f, 0.85f));
	const bool pressed = ImGui::Button (id, ImVec2 (kResetButtonSize, kResetButtonSize));
	ImGui::PopStyleColor ();

	const ImVec2 mn  = ImGui::GetItemRectMin ();
	const ImVec2 mx  = ImGui::GetItemRectMax ();
	const ImU32  col = ImGui::GetColorU32 (ImGuiCol_Text, enabled ? 1.0f : 0.45f);
	ImDrawList  *dl  = ImGui::GetWindowDrawList ();

	const ImVec2 c ((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
	const float  r  = kResetButtonSize * 0.27f;
	const float  a0 = kPi * 0.35f;
	const float  a1 = kPi * 1.85f;

	dl->PathArcTo (c, r, a0, a1, 24);
	dl->PathStroke (col, 0, 1.5f);

	const ImVec2 p (c.x + r * cosf (a1), c.y + r * sinf (a1));
	const ImVec2 dir (cosf (a1), sinf (a1));
	const ImVec2 tang (-dir.y, dir.x);
	const float  head = 3.4f;

	dl->AddTriangleFilled (ImVec2 (p.x + tang.x * head * 1.4f, p.y + tang.y * head * 1.4f),
	                       ImVec2 (p.x + dir.x * head, p.y + dir.y * head),
	                       ImVec2 (p.x - dir.x * head, p.y - dir.y * head), col);

	ImGui::SetItemTooltip ("Reset to the original value");

	if (!enabled)
		ImGui::EndDisabled ();

	return pressed ? 1 : 0;
}

void QR_GUI_PushDisabled (int disabled)
{
	if (!disabled)
		return;

	ImGui::BeginDisabled ();
	++g_disabled_depth;
}

void QR_GUI_PopDisabled (void)
{
	if (g_disabled_depth <= 0)
		return;

	ImGui::EndDisabled ();
	--g_disabled_depth;
}

int QR_GUI_Section (const char *label, int default_open)
{
	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_Framed;
	if (default_open)
		flags |= ImGuiTreeNodeFlags_DefaultOpen;

	return ImGui::CollapsingHeader (label, flags) ? 1 : 0;
}



// The cursor position ImGui last saw.
void QR_GUI_GetMousePos (float *x, float *y)
{
	if (!g_ready)
	{
		if (x)
			*x = 0.0f;
		if (y)
			*y = 0.0f;
		return;
	}

	const ImVec2 pos = g_has_cached_mouse_pos
	    ? ImVec2 (g_cached_mouse_x, g_cached_mouse_y)
	    : ImGui::GetIO ().MousePos;

	if (x)
		*x = pos.x;
	if (y)
		*y = pos.y;
}

// ----- the rt_stats readout -----

namespace
{

constexpr float kOverlayBaseFont = 28.0f;
constexpr float kOverlayLabelW   = 216.0f;
constexpr float kOverlayValueW   = 144.0f;
constexpr float kOverlayGraphW   = 236.0f;
constexpr float kOverlayGraphH   = 26.0f;
constexpr float kOverlayGapX     = 12.0f;
constexpr float kOverlayRowW     = kOverlayLabelW + kOverlayValueW + kOverlayGapX + kOverlayGraphW;

constexpr uint32_t kOverlayBudgetGreen  = 0xFF4DFF4Du;
constexpr uint32_t kOverlayBudgetYellow = 0xFF33CCFFu;
constexpr uint32_t kOverlayBudgetRed    = 0xFF4D4DFFu;
constexpr uint32_t kOverlayBudgetNone   = 0xFFD3D3D3u;

float   g_overlay_scale = 1.0f;
float   g_overlay_font_size = kOverlayBaseFont;
ImFont *g_overlay_font = nullptr;
float   g_overlay_mono_size = kOverlayBaseFont;
ImFont *g_overlay_mono_font = nullptr;

bool g_overlay_group = false;
bool g_overlay_first = true;

void ResetOverlayState (void)
{
	g_overlay_scale = 1.0f;
	g_overlay_font_size = kOverlayBaseFont;
	g_overlay_font = nullptr;
	g_overlay_mono_size = kOverlayBaseFont;
	g_overlay_mono_font = nullptr;
	g_overlay_group = false;
	g_overlay_first = true;
}

void OverlaySparkline (ImDrawList *dl, const ImVec2 &p, float w, float h, const float *v, int n, ImU32 col)
{
	const float scale = g_overlay_scale;

	dl->AddRectFilled (p, ImVec2 (p.x + w, p.y + h), IM_COL32 (0, 0, 0, 110), 4.0f * scale);

	float vmax = 0.0f;
	for (int i = 0; i < n; i++)
		if (v[i] > vmax)
			vmax = v[i];

	if (vmax < 1e-4f)
		vmax = 1e-4f;
	vmax *= 1.15f;

	const float pad = 2.0f * scale;
	const float x0 = p.x + pad, x1 = p.x + w - pad;
	const float y0 = p.y + pad, y1 = p.y + h - pad;
	const float dy = y1 - y0;

	ImVec2 pts[128];
	if (n > (int)(sizeof (pts) / sizeof (pts[0])))
		n = (int)(sizeof (pts) / sizeof (pts[0]));

	for (int i = 0; i < n; i++)
	{
		const float t = (float)i / (float)(n - 1);
		pts[i] = ImVec2 (x0 + t * (x1 - x0), y1 - (v[i] / vmax) * dy);
	}

	const ImU32 fill = (col & 0x00FFFFFFu) | 0x28000000u;
	for (int i = 1; i < n; i++)
		dl->AddQuadFilled (ImVec2 (pts[i - 1].x, y1), pts[i - 1], pts[i], ImVec2 (pts[i].x, y1), fill);

	dl->AddPolyline (pts, n, col, ImDrawFlags_None, g_overlay_scale > 0.75f ? 2.0f : 1.0f);
}

ImU32 OverlayBudgetColor (float ms, float warn_ms, float crit_ms)
{
	if (ms >= crit_ms)
		return PackedColorToU32 (kOverlayBudgetRed);
	if (ms >= warn_ms)
		return PackedColorToU32 (kOverlayBudgetYellow);

	return PackedColorToU32 (kOverlayBudgetGreen);
}

void OverlaySparklineBudget (ImDrawList *dl, const ImVec2 &p, float w, float h, const float *v, int n, float warn_ms, float crit_ms)
{
	const float scale = g_overlay_scale;

	dl->AddRectFilled (p, ImVec2 (p.x + w, p.y + h), IM_COL32 (0, 0, 0, 110), 4.0f * scale);

	float vmax = 0.0f;
	for (int i = 0; i < n; i++)
		if (v[i] > vmax)
			vmax = v[i];

	if (vmax < 1e-4f)
		vmax = 1e-4f;
	vmax *= 1.15f;

	const float pad = 2.0f * scale;
	const float x0 = p.x + pad, x1 = p.x + w - pad;
	const float y0 = p.y + pad, y1 = p.y + h - pad;
	const float dy = y1 - y0;
	const float thickness = g_overlay_scale > 0.75f ? 2.0f : 1.0f;

	ImVec2 pts[128];
	if (n > (int)(sizeof (pts) / sizeof (pts[0])))
		n = (int)(sizeof (pts) / sizeof (pts[0]));

	for (int i = 0; i < n; i++)
	{
		const float t = (float)i / (float)(n - 1);
		pts[i] = ImVec2 (x0 + t * (x1 - x0), y1 - (v[i] / vmax) * dy);
	}

	for (int i = 1; i < n; i++)
	{
		const float peak = v[i - 1] > v[i] ? v[i - 1] : v[i];
		const ImU32 col = OverlayBudgetColor (peak, warn_ms, crit_ms);
		const ImU32 fill = (col & 0x00FFFFFFu) | 0x28000000u;

		dl->AddQuadFilled (ImVec2 (pts[i - 1].x, y1), pts[i - 1], pts[i], ImVec2 (pts[i].x, y1), fill);
		dl->AddLine (pts[i - 1], pts[i], col, thickness);
	}
}

}

void QR_GUI_OverlayBegin (const char *id, float x, float y, float alpha, const char *title, int columnCount)
{
	if (!g_ready)
		return;

	const ImGuiIO &io = ImGui::GetIO ();

	float scale = 1.0f;
	if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
	{
		const float scale_x = io.DisplaySize.x / 3840.0f;
		const float scale_y = io.DisplaySize.y / 2160.0f;
		scale = scale_x < scale_y ? scale_x : scale_y;
	}
	if (scale > 1.0f)
		scale = 1.0f;
	if (scale < 0.5f)
		scale = 0.5f;

	float   font_size = kOverlayBaseFont * scale;
	float   best_diff = FLT_MAX;
	const float max_font_size = io.DisplaySize.x > 0.0f && columnCount > 0
	    ? kOverlayBaseFont * io.DisplaySize.x / (columnCount * (kOverlayRowW + kOverlayGapX) + 32.0f)
	    : kOverlayBaseFont;
	font_size = std::min (font_size, std::max (kOverlayFontSizes[0], max_font_size));

	g_overlay_font = nullptr;
	g_overlay_font_size = font_size;
	g_overlay_mono_font = nullptr;
	g_overlay_mono_size = font_size;

	for (int i = 0; i < kOverlayFontSizeCount; i++)
	{
		if (g_stats_fonts[i] == nullptr || (i > 0 && kOverlayFontSizes[i] > max_font_size))
			continue;

		const float diff = std::fabs (kOverlayFontSizes[i] - font_size);
		if (diff < best_diff)
		{
			best_diff = diff;
			g_overlay_font = g_stats_fonts[i];
			g_overlay_mono_font = g_stats_mono_fonts[i];
			g_overlay_font_size = kOverlayFontSizes[i];
			g_overlay_mono_size = kOverlayFontSizes[i];
		}
	}

	g_overlay_scale = g_overlay_font_size / kOverlayBaseFont;

	ImGui::SetNextWindowPos (ImVec2 (x * g_overlay_scale, y * g_overlay_scale), ImGuiCond_Always);
	ImGui::SetNextWindowBgAlpha (alpha);

	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
	                               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
	                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoBringToFrontOnFocus;

	ImGui::PushStyleVar (ImGuiStyleVar_WindowPadding, ImVec2 (16.0f * g_overlay_scale, 12.0f * g_overlay_scale));
	ImGui::PushStyleVar (ImGuiStyleVar_ItemSpacing, ImVec2 (12.0f * g_overlay_scale, 4.0f * g_overlay_scale));
	ImGui::PushStyleColor (ImGuiCol_WindowBg, ImVec4 (0.09f, 0.09f, 0.095f, 1.0f));
	ImGui::PushStyleColor (ImGuiCol_Border, ImVec4 (0.32f, 0.32f, 0.32f, 1.0f));
	ImGui::PushFont (g_overlay_font, g_overlay_font_size);

	ImGui::Begin (id, nullptr, flags);

	if (title && title[0])
		ImGui::TextColored (ImVec4 (1.0f, 0.55f, 0.25f, 1.0f), "%s", title);

	g_overlay_group = true;
	g_overlay_first = true;
	ImGui::BeginGroup ();
}

static void QR_GUI_DrawTabPill (
	ImDrawList *dl, ImFont *font, float font_size, const char *label, bool active, bool same_line_after)
{
	const float  pad_x = 10.0f * g_overlay_scale;
	const float  pad_y = 4.0f * g_overlay_scale;
	const float  gap_x = 6.0f * g_overlay_scale;
	const float  rounding = 5.0f * g_overlay_scale;
	const ImVec2 ts = font->CalcTextSizeA (font_size, FLT_MAX, 0.0f, label);
	const float  pill_w = ts.x + pad_x * 2.0f;
	const float  pill_h = ts.y + pad_y * 2.0f;
	const ImVec2 pos = ImGui::GetCursorScreenPos ();
	const ImVec2 p1 (pos.x + pill_w, pos.y + pill_h);

	ImGui::Dummy (ImVec2 (pill_w, pill_h));

	const ImU32 fill = active ? IM_COL32 (255, 140, 64, 85) : IM_COL32 (255, 255, 255, 18);
	const ImU32 border = active ? IM_COL32 (255, 155, 80, 220) : IM_COL32 (255, 255, 255, 45);
	const ImU32 text_col = active ? IM_COL32 (255, 255, 255, 255) : IM_COL32 (195, 195, 195, 230);

	dl->AddRectFilled (pos, p1, fill, rounding);
	dl->AddRect (pos, p1, border, rounding);
	dl->AddText (font, font_size, ImVec2 (pos.x + pad_x, pos.y + pad_y), text_col, label);

	if (same_line_after)
		ImGui::SameLine (0.0f, gap_x);
}

void QR_GUI_OverlayTabBar (const char *const *labels, int count, int activeIndex, const char *hint)
{
	if (!g_ready || labels == nullptr || count <= 0)
		return;

	if (g_overlay_group && g_overlay_first)
		ImGui::EndGroup ();

	ImDrawList *dl = ImGui::GetWindowDrawList ();
	ImFont     *font = (g_overlay_font != nullptr) ? g_overlay_font : ImGui::GetFont ();
	const float font_size = (g_overlay_font != nullptr) ? g_overlay_font_size : ImGui::GetFontSize ();

	ImGui::Dummy (ImVec2 (0.0f, 2.0f * g_overlay_scale));
	for (int i = 0; i < count; i++)
	{
		const char *label = (labels[i] != nullptr) ? labels[i] : "";
		QR_GUI_DrawTabPill (dl, font, font_size, label, i == activeIndex, i + 1 < count);
	}

	if (hint && hint[0])
		ImGui::TextColored (ImVec4 (0.62f, 0.62f, 0.62f, 1.0f), "%s", hint);

	ImGui::Separator ();
	ImGui::Dummy (ImVec2 (0.0f, 3.0f * g_overlay_scale));

	g_overlay_group = true;
	g_overlay_first = true;
	ImGui::BeginGroup ();
}

void QR_GUI_OverlaySection (const char *title)
{
	if (!g_ready)
		return;

	if (g_overlay_group)
	{
		if (!g_overlay_first)
		{
			ImGui::EndGroup ();
			ImGui::SameLine ();
			if (ImGui::GetCursorScreenPos ().x + kOverlayRowW * g_overlay_scale + 16.0f * g_overlay_scale > ImGui::GetIO ().DisplaySize.x)
				ImGui::NewLine ();
			ImGui::BeginGroup ();
		}
		g_overlay_first = false;
	}

	if (title && title[0])
	{
		ImGui::Dummy (ImVec2 (0.0f, 4.0f * g_overlay_scale));
		ImGui::TextColored (ImVec4 (0.85f, 0.85f, 0.85f, 1.0f), "%s", title);
		ImGui::Dummy (ImVec2 (0.0f, 2.0f * g_overlay_scale));
	}
}

void QR_GUI_OverlayRow (const char *label, const char *value, const float *samples, int count, uint32_t color)
{
	if (!g_ready)
		return;

	ImDrawList  *dl = ImGui::GetWindowDrawList ();
	const float  label_w = kOverlayLabelW * g_overlay_scale;
	const float  value_w = kOverlayValueW * g_overlay_scale;
	const float  graph_w = kOverlayGraphW * g_overlay_scale;
	const float  graph_h = kOverlayGraphH * g_overlay_scale;
	const float  gap_x = kOverlayGapX * g_overlay_scale;
	const float  row_w = kOverlayRowW * g_overlay_scale;
	const float  line_h = ImGui::GetTextLineHeight ();
	const float  row_h = line_h > graph_h + 8.0f * g_overlay_scale ? line_h : graph_h + 8.0f * g_overlay_scale;
	const ImVec2 pos = ImGui::GetCursorScreenPos ();
	const ImU32   col = PackedColorToU32 (color);
	ImFont *font = (g_overlay_mono_font != nullptr) ? g_overlay_mono_font : ImGui::GetFont ();
	const float   font_size = (g_overlay_mono_font != nullptr) ? g_overlay_mono_size : ImGui::GetFontSize ();

	ImGui::Dummy (ImVec2 (row_w, row_h));

	dl->AddText (font, font_size, pos, col, label ? label : "");

	if (value && value[0])
	{
		const ImVec2 ts = font->CalcTextSizeA (font_size, FLT_MAX, 0.0f, value);
		dl->AddText (font, font_size, ImVec2 (pos.x + label_w + value_w - ts.x, pos.y), col, value);
	}

	if (samples && count >= 2)
	{
		const ImVec2 graph (pos.x + label_w + value_w + gap_x, pos.y + (row_h - graph_h) * 0.5f);
		OverlaySparkline (dl, graph, graph_w, graph_h, samples, count, col);
	}
}

void QR_GUI_OverlayBudgetRow (const char *label, const char *value, const float *samples, int count, float warn_ms, float crit_ms)
{
	if (!g_ready)
		return;

	ImDrawList  *dl = ImGui::GetWindowDrawList ();
	const float  label_w = kOverlayLabelW * g_overlay_scale;
	const float  value_w = kOverlayValueW * g_overlay_scale;
	const float  graph_w = kOverlayGraphW * g_overlay_scale;
	const float  graph_h = kOverlayGraphH * g_overlay_scale;
	const float  gap_x = kOverlayGapX * g_overlay_scale;
	const float  row_w = kOverlayRowW * g_overlay_scale;
	const float  line_h = ImGui::GetTextLineHeight ();
	const float  row_h = line_h > graph_h + 8.0f * g_overlay_scale ? line_h : graph_h + 8.0f * g_overlay_scale;
	const ImVec2 pos = ImGui::GetCursorScreenPos ();
	const ImU32  col = (samples && count > 0) ? OverlayBudgetColor (samples[count - 1], warn_ms, crit_ms)
	                                          : PackedColorToU32 (kOverlayBudgetNone);
	ImFont *font = (g_overlay_mono_font != nullptr) ? g_overlay_mono_font : ImGui::GetFont ();
	const float   font_size = (g_overlay_mono_font != nullptr) ? g_overlay_mono_size : ImGui::GetFontSize ();

	ImGui::Dummy (ImVec2 (row_w, row_h));

	dl->AddText (font, font_size, pos, col, label ? label : "");

	if (value && value[0])
	{
		const ImVec2 ts = font->CalcTextSizeA (font_size, FLT_MAX, 0.0f, value);
		dl->AddText (font, font_size, ImVec2 (pos.x + label_w + value_w - ts.x, pos.y), col, value);
	}

	if (samples && count >= 2)
	{
		const ImVec2 graph (pos.x + label_w + value_w + gap_x, pos.y + (row_h - graph_h) * 0.5f);
		OverlaySparklineBudget (dl, graph, graph_w, graph_h, samples, count, warn_ms, crit_ms);
	}
}

void QR_GUI_OverlayNote (const char *text)
{
	if (!g_ready)
		return;

	ImGui::TextColored (ImVec4 (0.62f, 0.62f, 0.62f, 1.0f), "%s", text ? text : "");
}

void QR_GUI_OverlayEnd (void)
{
	if (!g_ready)
		return;

	if (g_overlay_group)
	{
		ImGui::EndGroup ();
		g_overlay_group = false;
	}

	ImGui::End ();
	ImGui::PopFont ();
	ImGui::PopStyleColor (2);
	ImGui::PopStyleVar (2);
}
