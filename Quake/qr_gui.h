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

// qr_gui.h -- Dear ImGui bridge for QuakeRay host overlays and dialogs.
//
// The host stays C: this header exposes ImGui as a small function set for host
// overlays and dialogs. The C++ side (qr_gui.cpp) owns the ImGui context, the
// SDL2 input backend, the style and fonts, and the render backend: ImGui draw
// lists are uploaded through qrUploadRasterizedGeometry (SWAPCHAIN render
// type) with per-draw scissor, so no ImGui Vulkan pipelines or descriptor
// pools exist next to the renderer.

#ifndef QR_GUI_H
#define QR_GUI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Creates the ImGui context, the SDL2 input backend and the font atlas.
// qr_instance is the QrInstance the draw lists are uploaded to; font_data (if
// non-NULL, allocated with malloc) transfers ownership to the bridge and is
// freed on failure/early-return or during QR_GUI_Shutdown. Passing NULL uses
// the default ImGui font.
void QR_GUI_Init (void *sdl_window, void *qr_instance, void *font_data, int font_size);
int  QR_GUI_Ready (void);
void QR_GUI_Shutdown (void);

// Runs main-thread-only SDL2 platform updates (window metrics, mouse/focus
// sync, deferred clipboard/IME flushes) before the render task graph is
// submitted, so SCR_DrawGUI on a worker thread never touches SDL2 APIs.
void QR_GUI_PrepareMainThreadFrame (float dt);

// One ImGui frame. Returns 0 when the bridge is not ready or a frame is
// already open (nested callers like RT_DtalDebugDrawGui reuse the active
// frame). frame_id is kept for ABI compatibility; multiple SCR_UpdateScreen
// calls within the same host frame are allowed once the prior frame ends. The
// viewport is the drawable rect in GL convention (x, y, width, height) plus
// the height of the whole drawable (for the Vulkan Y flip of the viewport).
int  QR_GUI_BeginFrame (unsigned int frame_id, float dt, int x, int y, int width, int height, int drawable_height);

// Builds the draw data and uploads it to the rasterizer. Must be called in the
// same frame as QR_GUI_BeginFrame.
void QR_GUI_EndFrame (void);

// Feeds one SDL_Event (as const void *) into ImGui, returns 1 if the GUI wants
// the event and the engine must not handle it.
int  QR_GUI_ProcessEvent (const void *sdl_event);

// Clears stuck ImGui key/modifier/mouse button state and queued input events
// across UI mode transitions. Safe no-op when the bridge is not ready.
void QR_GUI_ClearInputState (void);

// Returns 1 while a GUI text field has keyboard focus.
int  QR_GUI_WantsKeyboard (void);
// Tells ImGui to draw the mouse cursor itself.
void QR_GUI_SetMouseCursor (int enable);

// ----- panels, dialogs & canvas widgets -----

void QR_GUI_BeginPanel (const char *id, int x, int y, int width, int height);
void QR_GUI_EndPanel (void);

void QR_GUI_Backdrop (float alpha);
int  QR_GUI_BeginDialog (const char *title, float width);
void QR_GUI_EndDialog (void);

int  QR_GUI_Canvas (const char *id, float width, float height, float *out_x, float *out_y);
void QR_GUI_CanvasLine (float x0, float y0, float x1, float y1, uint32_t argb, float thickness);
void QR_GUI_CanvasRect (float x0, float y0, float x1, float y1, uint32_t argb);
void QR_GUI_CanvasCircle (float cx, float cy, float radius, uint32_t argb, float thickness, int filled);
void QR_GUI_CanvasText (float x, float y, uint32_t argb, const char *text);
void QR_GUI_BeginScroll (void);
void QR_GUI_EndScroll (void);

void QR_GUI_LabelDim (const char *text);
void QR_GUI_LabelRight (const char *text);
void QR_GUI_Separator (void);
void QR_GUI_SectionHeader (const char *label);
void QR_GUI_SectionTitle (const char *label);
void QR_GUI_Spacing (void);
void QR_GUI_SameLine (void);
void QR_GUI_Tooltip (const char *text);
// Widens the padding of the dialog opened between these two calls.
void QR_GUI_PushWindowPadding (float x, float y);
void QR_GUI_PopWindowPadding (void);
// Width of a string in the current font.
float QR_GUI_TextWidth (const char *text);
// 1 while the left or right Ctrl key is held.
int  QR_GUI_CtrlDown (void);

int  QR_GUI_Button (const char *label);
int  QR_GUI_Checkbox (const char *label, int *value, const char *tooltip);
int  QR_GUI_SliderFloatFmt (const char *label, float *value, float min, float max, const char *format, const char *tooltip);
int  QR_GUI_Combo (const char *label, int *value, const char *const *items, int count, const char *tooltip);
int  QR_GUI_ComboFiltered (const char *label, int *value, const char *const *items, int count, const char *tooltip);
int  QR_GUI_ResetButton (const char *label, int enabled);
void QR_GUI_PushDisabled (int disabled);
void QR_GUI_PopDisabled (void);
int  QR_GUI_Section (const char *label, int default_open);

// ----- the rt_stats readout -----

void QR_GUI_OverlayBegin (const char *id, float x, float y, float alpha, const char *title, int columnCount);
void QR_GUI_OverlayTabBar (const char *const *labels, int count, int activeIndex, const char *hint);
void QR_GUI_OverlaySection (const char *title);
void QR_GUI_OverlayEnd (void);
void QR_GUI_OverlayRow (const char *label, const char *value, const float *samples, int count, uint32_t color);
void QR_GUI_OverlayBudgetRow (const char *label, const char *value, const float *samples, int count, float warn_ms, float crit_ms);
void QR_GUI_OverlayNote (const char *text);

// The cursor position ImGui last saw.
void QR_GUI_GetMousePos (float *x, float *y);

#ifdef __cplusplus
}
#endif

#endif /* QR_GUI_H */
