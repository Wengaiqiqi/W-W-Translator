#ifndef GT_UI_DRAW_H
#define GT_UI_DRAW_H

#include "common.h"

#define UI_COL_CANVAS        RGB(246, 248, 251)
#define UI_COL_SIDEBAR       RGB(238, 242, 247)
#define UI_COL_CARD          RGB(255, 255, 255)
#define UI_COL_CARD_BORDER   RGB(228, 233, 242)
#define UI_COL_DIVIDER       RGB(226, 232, 240)
#define UI_COL_INPUT_BG      RGB(249, 250, 252)
#define UI_COL_INPUT_BORDER  RGB(220, 227, 238)
#define UI_COL_INPUT_HOVER   RGB(184, 196, 217)
#define UI_COL_PRIMARY       RGB(91, 106, 240)
#define UI_COL_PRIMARY_HOVER RGB(75, 89, 226)
#define UI_COL_PRIMARY_SOFT  RGB(238, 240, 255)
#define UI_COL_TEXT          RGB(30, 41, 59)
#define UI_COL_TEXT_SEC      RGB(71, 85, 105)
#define UI_COL_TEXT_MUTED    RGB(138, 153, 173)
#define UI_COL_SUCCESS_BG    RGB(236, 253, 245)
#define UI_COL_SUCCESS_FG    RGB(5, 150, 105)
#define UI_COL_DANGER_BG     RGB(254, 226, 226)
#define UI_COL_DANGER_FG     RGB(220, 38, 38)
#define UI_COL_SWITCH_OFF    RGB(203, 213, 225)

typedef struct {
    HDC       hdc;
    HBITMAP   hbmp;
    HGDIOBJ   old_bmp;
    uint32_t *px;
    int       w;
    int       h;
    RECT      clip;
} UiCanvas;

bool ui_canvas_init(UiCanvas *cv, HDC ref_dc, int w, int h);
bool ui_canvas_ensure(UiCanvas *cv, HDC ref_dc, int w, int h);
void ui_canvas_free(UiCanvas *cv);
void ui_canvas_clip(UiCanvas *cv, const RECT *rect);
void ui_canvas_clear(UiCanvas *cv, COLORREF col, BYTE alpha);
void ui_canvas_premultiply(UiCanvas *cv);
void ui_canvas_force_alpha_rect(UiCanvas *cv, RECT r, BYTE alpha);

void ui_fill_rect(UiCanvas *cv, RECT r, COLORREF col, BYTE alpha);
void ui_fill_rrect(UiCanvas *cv, RECT r, float radius, COLORREF fill_col, BYTE alpha);
void ui_stroke_rrect(UiCanvas *cv, RECT r, float radius, float thickness, COLORREF border_col, BYTE alpha);
void ui_shadow_rrect(UiCanvas *cv, RECT r, float radius, float blur, int offset_y, COLORREF col, BYTE max_alpha);
void ui_glow_rrect(UiCanvas *cv, RECT r, float radius, float spread, COLORREF glow_col, BYTE max_alpha);

void ui_draw_switch(UiCanvas *cv, RECT r, bool on, bool hover, bool disabled);
void ui_draw_chevron(UiCanvas *cv, int cx, int cy, float half_size, bool up, COLORREF col);
void ui_draw_check(UiCanvas *cv, int cx, int cy, float scale, COLORREF col);
void ui_draw_pin(UiCanvas *cv, int cx, int cy, float scale, COLORREF col);
void ui_draw_close_x(UiCanvas *cv, int cx, int cy, float half_size, COLORREF col);
void ui_draw_min_bar(UiCanvas *cv, int cx, int cy, float half_size, COLORREF col);
void ui_draw_circle(UiCanvas *cv, float cx, float cy, float radius, COLORREF col, BYTE alpha);
void ui_draw_text(UiCanvas *cv, const wchar_t *text, RECT r, HFONT font, COLORREF col, UINT dt_flags);

HFONT ui_create_font(UINT dpi, int pt_size, int weight);
HICON ui_create_app_icon(int size_px);

#endif /* GT_UI_DRAW_H */
