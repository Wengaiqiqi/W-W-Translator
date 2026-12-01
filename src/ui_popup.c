#include "ui_popup.h"
#include "ui_draw.h"
#include "config.h"
#include "clipboard_input.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <math.h>

#define TOAST_CLASS_W     L"GT_StatusToastWnd"
#define CARD_CLASS_W      L"GT_TranslateCardWnd"
#define TRAYMENU_CLASS_W  L"GT_SoftTrayMenuWnd"

#define ID_TIMER_COPIED_RESET 103
#define ID_TIMER_DOTS_ANIM    104
#define ID_TIMER_DOTS_SHOW    105
#define DOTS_SHOW_DELAY_MS   125
#define DOTS_WIDTH           19
#define DOTS_HEIGHT          13
#define ID_CARD_BODY_EDIT     201
#define TRAY_ITEM_COUNT       6

typedef enum {
    CARD_BUTTON_NONE,
    CARD_BUTTON_COPY,
    CARD_BUTTON_PIN,
    CARD_BUTTON_CLOSE
} CardButton;

static HINSTANCE g_hinst = NULL;
static HWND g_hwnd_main = NULL;
static HWND g_hwnd_toast = NULL;
static HWND g_hwnd_popup = NULL;
static HWND g_hwnd_card_edit = NULL;
static HWND g_hwnd_card_tooltip = NULL;
static HWND g_hwnd_tray_menu = NULL;

/* Floating dots state */
static UiCanvas g_dots_cv = {0};
static InputTarget g_dots_target;
static POINT g_dots_position;
static int g_dots_width;
static UINT g_dots_dpi = 96;
static ULONGLONG g_dots_started;
static bool g_dots_motion;

/* Card state */
static wchar_t *g_card_title = NULL;
static wchar_t *g_card_body_raw = NULL;
static bool     g_card_pinned = false;
static bool     g_card_copied = false;
static bool     g_card_loading = false;
static CardButton g_card_hover_btn = CARD_BUTTON_NONE;
static bool     g_card_tracking = false;
static HBRUSH   g_card_edit_brush = NULL;
static HFONT    g_card_edit_font = NULL;
static HFONT    g_card_title_font = NULL;
static HFONT    g_card_btn_font = NULL;
static UINT     g_card_font_dpi = 0;
static UiCanvas g_card_cv = {0};
static UINT     g_card_dpi = 96;

static RECT g_btn_copy_rc = {0};
static RECT g_btn_pin_rc = {0};
static RECT g_btn_close_rc = {0};

/* Soft Tray Menu state */
static AppConfig g_tray_cfg;
static int      g_tray_hover = -1;
static bool     g_tray_tracking = false;
static RECT     g_tray_item_rc[TRAY_ITEM_COUNT];
static int      g_tray_div_y[2];
static HFONT    g_tray_font = NULL;
static HFONT    g_tray_bold_font = NULL;
static UINT     g_tray_font_dpi = 0;
static UiCanvas g_tray_cv = {0};

static void destroy_card_fonts(void) {
    if (g_card_edit_font) { DeleteObject(g_card_edit_font); g_card_edit_font = NULL; }
    if (g_card_title_font) { DeleteObject(g_card_title_font); g_card_title_font = NULL; }
    if (g_card_btn_font) { DeleteObject(g_card_btn_font); g_card_btn_font = NULL; }
    g_card_font_dpi = 0;
}

static void ensure_card_fonts(UINT dpi) {
    if (dpi == 0) dpi = 96;
    if (g_card_font_dpi == dpi && g_card_edit_font && g_card_title_font && g_card_btn_font) {
        return;
    }
    destroy_card_fonts();
    g_card_edit_font = ui_create_font(dpi, 10, FW_NORMAL);
    g_card_title_font = ui_create_font(dpi, 9, FW_SEMIBOLD);
    g_card_btn_font = ui_create_font(dpi, 8, FW_NORMAL);
    g_card_font_dpi = dpi;
}

static void destroy_tray_fonts(void) {
    if (g_tray_font) { DeleteObject(g_tray_font); g_tray_font = NULL; }
    if (g_tray_bold_font) { DeleteObject(g_tray_bold_font); g_tray_bold_font = NULL; }
    g_tray_font_dpi = 0;
}

static void ensure_tray_fonts(UINT dpi) {
    if (dpi == 0) dpi = 96;
    if (g_tray_font_dpi == dpi && g_tray_font && g_tray_bold_font) {
        return;
    }
    destroy_tray_fonts();
    g_tray_font = ui_create_font(dpi, 9, FW_NORMAL);
    g_tray_bold_font = ui_create_font(dpi, 9, FW_SEMIBOLD);
    g_tray_font_dpi = dpi;
}

static void enable_light_rounded_frame(HWND hwnd) {
    DWORD pref = 2; /* DWMWCP_ROUND */
    DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof(pref));
    BOOL dark = FALSE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    COLORREF border = UI_COL_CARD_BORDER;
    DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
}

static void clamp_to_monitor_work_area(POINT anchor, int w, int h, int *out_x, int *out_y) {
    HMONITOR hMon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        work = mi.rcWork;
    }

    int x = anchor.x;
    int y = anchor.y;
    if (x + w > work.right - 6) x = work.right - w - 6;
    if (y + h > work.bottom - 6) y = work.bottom - h - 6;
    if (x < work.left + 6) x = work.left + 6;
    if (y < work.top + 6) y = work.top + 6;
    *out_x = x;
    *out_y = y;
}

static wchar_t *normalize_crlf_alloc(const wchar_t *src) {
    if (!src) return gt_wcsdup(L"");
    size_t len = wcslen(src);
    size_t extra = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] == L'\n' && (i == 0 || src[i - 1] != L'\r')) extra++;
    }
    wchar_t *out = (wchar_t *)malloc((len + extra + 1) * sizeof(wchar_t));
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] == L'\n' && (i == 0 || src[i - 1] != L'\r')) out[j++] = L'\r';
        out[j++] = src[i];
    }
    out[j] = L'\0';
    return out;
}

/* ---------------- Rewrite Progress ---------------- */

static bool render_dots_layered(bool place_window, ULONGLONG now) {
    UiCanvas *canvas = &g_dots_cv;
    int width = g_dots_width;
    int height = dpi_scale(DOTS_HEIGHT, g_dots_dpi);
    if (!ui_canvas_ensure(canvas, NULL, width, height)) return false;

    float scale = (float)g_dots_dpi / 96.0f;
    ui_canvas_clear(canvas, UI_COL_CARD, 0);

    float phase = (float)((now - g_dots_started) % 1170) * (6.2831853f / 1170.0f);
    for (int i = 0; i < 3; i++) {
        float wave = g_dots_motion ? (1.0f + sinf(phase - (float)i * 2.0943951f)) * 0.5f : 0.5f;
        float x = 2.0f * scale + (float)i * ((float)width - 4.0f * scale) / 2.0f;
        float y = (float)height / 2.0f + 0.5f * scale - wave * 2.0f * scale;
        ui_draw_circle(canvas, x, y, (1.6f + 0.35f * wave) * scale,
                       UI_COL_PRIMARY, (BYTE)(125.0f + 125.0f * wave));
    }

    ui_canvas_premultiply(canvas);
    SIZE size = {width, height};
    POINT source = {0, 0};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(g_hwnd_toast, NULL, place_window ? &g_dots_position : NULL,
                               &size, canvas->hdc, &source, 0, &blend, ULW_ALPHA) != FALSE;
}

static LRESULT CALLBACK toast_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_ERASEBKGND:
            return 1;

        case WM_TIMER:
            if (wParam != ID_TIMER_DOTS_SHOW && wParam != ID_TIMER_DOTS_ANIM) break;
            if (!g_dots_target.window) return 0;
            if (!input_target_is_current(g_dots_target)) {
                ui_dots_hide();
                return 0;
            }

            ULONGLONG now = GetTickCount64();
            if (wParam == ID_TIMER_DOTS_SHOW && now - g_dots_started >= DOTS_SHOW_DELAY_MS) {
                KillTimer(hwnd, ID_TIMER_DOTS_SHOW);
                if (!render_dots_layered(true, now)) {
                    ui_dots_hide();
                    return 0;
                }
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                SetTimer(hwnd, ID_TIMER_DOTS_ANIM, g_dots_motion ? 33 : 150, NULL);
            } else if (wParam == ID_TIMER_DOTS_ANIM && g_dots_motion && IsWindowVisible(hwnd)) {
                render_dots_layered(false, now);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ui_dots_show(InputTarget target, POINT anchor) {
    if (!g_hwnd_toast || !input_target_is_current(target)) return;

    HMONITOR monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONULL);
    MONITORINFO info = {sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info) || !PtInRect(&info.rcWork, anchor)) return;
    g_dots_dpi = get_dpi_for_point(anchor);
    g_dots_width = min(dpi_scale(DOTS_WIDTH, g_dots_dpi), info.rcWork.right - anchor.x);
    if (g_dots_width < dpi_scale(13, g_dots_dpi)) return;
    g_dots_position = (POINT){anchor.x, anchor.y - dpi_scale(DOTS_HEIGHT, g_dots_dpi) / 2};
    BOOL motion = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &motion, 0);
    g_dots_motion = motion != FALSE;
    g_dots_target = target;
    g_dots_started = GetTickCount64();
    SetTimer(g_hwnd_toast, ID_TIMER_DOTS_SHOW, DOTS_SHOW_DELAY_MS, NULL);
}

void ui_dots_hide(void) {
    if (!g_dots_target.window) return;
    g_dots_target = (InputTarget){0};
    KillTimer(g_hwnd_toast, ID_TIMER_DOTS_SHOW);
    KillTimer(g_hwnd_toast, ID_TIMER_DOTS_ANIM);
    if (IsWindowVisible(g_hwnd_toast)) ShowWindow(g_hwnd_toast, SW_HIDE);
}


/* ---------------- Soft White Translation Card ---------------- */

static void sync_card_tooltip_rects(HWND hwnd, UINT message) {
    if (!g_hwnd_card_tooltip) return;
    TOOLINFOW tool = {0};
    tool.cbSize = sizeof(tool);
    tool.uFlags = TTF_SUBCLASS;
    tool.hwnd = hwnd;
    tool.lpszText = LPSTR_TEXTCALLBACKW;
    tool.uId = CARD_BUTTON_PIN;
    tool.rect = g_btn_pin_rc;
    SendMessageW(g_hwnd_card_tooltip, message, 0, (LPARAM)&tool);
    tool.uId = CARD_BUTTON_CLOSE;
    tool.rect = g_btn_close_rc;
    SendMessageW(g_hwnd_card_tooltip, message, 0, (LPARAM)&tool);
}

static void layout_card_controls(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    UINT dpi = g_card_dpi ? g_card_dpi : 96;
    int header_h = dpi_scale(40, dpi);
    int pad = dpi_scale(14, dpi);
    int btn_h = dpi_scale(24, dpi);
    int btn_y = (header_h - btn_h) / 2;

    int icon_w = dpi_scale(26, dpi);
    int copy_w = dpi_scale(50, dpi);
    int gap = dpi_scale(6, dpi);

    g_btn_close_rc.right = rc.right - dpi_scale(10, dpi);
    g_btn_close_rc.left = g_btn_close_rc.right - icon_w;
    g_btn_close_rc.top = btn_y;
    g_btn_close_rc.bottom = btn_y + btn_h;

    g_btn_pin_rc.right = g_btn_close_rc.left - gap;
    g_btn_pin_rc.left = g_btn_pin_rc.right - icon_w;
    g_btn_pin_rc.top = btn_y;
    g_btn_pin_rc.bottom = btn_y + btn_h;

    g_btn_copy_rc.right = g_btn_pin_rc.left - gap;
    g_btn_copy_rc.left = g_btn_copy_rc.right - copy_w;
    g_btn_copy_rc.top = btn_y;
    g_btn_copy_rc.bottom = btn_y + btn_h;
    sync_card_tooltip_rects(hwnd, TTM_NEWTOOLRECTW);

    if (g_hwnd_card_edit) {
        int top = header_h + dpi_scale(10, dpi);
        int ew = rc.right - pad * 2;
        int eh = rc.bottom - top - pad;
        if (ew < 10) ew = 10;
        if (eh < 10) eh = 10;
        MoveWindow(g_hwnd_card_edit, pad, top, ew, eh, TRUE);
    }
}

static CardButton card_hit_button(POINT pt) {
    if (PtInRect(&g_btn_copy_rc, pt)) return CARD_BUTTON_COPY;
    if (PtInRect(&g_btn_pin_rc, pt)) return CARD_BUTTON_PIN;
    if (PtInRect(&g_btn_close_rc, pt)) return CARD_BUTTON_CLOSE;
    return CARD_BUTTON_NONE;
}

static void paint_card_actions(UiCanvas *cv, UINT dpi) {
    float radius = (float)dpi_scale(6, dpi);
    if (g_card_copied) {
        ui_fill_rrect(cv, g_btn_copy_rc, radius, UI_COL_SUCCESS_BG, 255);
    } else if (g_card_hover_btn == CARD_BUTTON_COPY) {
        ui_fill_rrect(cv, g_btn_copy_rc, radius, UI_COL_PRIMARY_SOFT, 255);
    }
    ui_draw_text(cv, g_card_copied ? L"已复制" : L"复制", g_btn_copy_rc, g_card_btn_font,
                 g_card_copied ? UI_COL_SUCCESS_FG : UI_COL_TEXT, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    if (g_card_pinned || g_card_hover_btn == CARD_BUTTON_PIN) {
        ui_fill_rrect(cv, g_btn_pin_rc, radius, UI_COL_PRIMARY_SOFT, 255);
    }
    int pin_x = (g_btn_pin_rc.left + g_btn_pin_rc.right) / 2;
    int center_y = (g_btn_pin_rc.top + g_btn_pin_rc.bottom) / 2;
    ui_draw_pin(cv, pin_x, center_y, (float)dpi / 96.0f, g_card_pinned ? UI_COL_PRIMARY : UI_COL_TEXT_SEC);

    bool close_hover = g_card_hover_btn == CARD_BUTTON_CLOSE;
    if (close_hover) {
        ui_fill_rrect(cv, g_btn_close_rc, radius, UI_COL_DANGER_BG, 255);
    }
    int close_x = (g_btn_close_rc.left + g_btn_close_rc.right) / 2;
    ui_draw_close_x(cv, close_x, center_y, (float)dpi_scale(4, dpi),
                    close_hover ? UI_COL_DANGER_FG : UI_COL_TEXT_SEC);
}

static LRESULT CALLBACK card_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE: {
            if (g_hwnd_card_edit) {
                RECT er;
                GetWindowRect(g_hwnd_card_edit, &er);
                POINT sp;
                GetCursorPos(&sp);
                if (PtInRect(&er, sp)) {
                    return MA_ACTIVATE;
                }
            }
            return MA_NOACTIVATE;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            layout_card_controls(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;

        case WM_DPICHANGED: {
            UINT new_dpi = HIWORD(wParam);
            const RECT *sug = (const RECT *)lParam;
            g_card_dpi = new_dpi;
            ensure_card_fonts(new_dpi);
            if (g_hwnd_card_edit && g_card_edit_font) {
                SendMessageW(g_hwnd_card_edit, WM_SETFONT, (WPARAM)g_card_edit_font, TRUE);
            }
            if (sug) {
                SetWindowPos(hwnd, NULL, sug->left, sug->top,
                             sug->right - sug->left, sug->bottom - sug->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            layout_card_controls(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_NCHITTEST: {
            LRESULT hit = DefWindowProcW(hwnd, msg, wParam, lParam);
            if (hit == HTCLIENT) {
                POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
                ScreenToClient(hwnd, &pt);
                UINT dpi = g_card_dpi ? g_card_dpi : 96;
                int header_h = dpi_scale(40, dpi);
                if (pt.y < header_h && card_hit_button(pt) == CARD_BUTTON_NONE) {
                    return HTCAPTION;
                }
            }
            return hit;
        }

        case WM_MOUSEMOVE: {
            if (!g_card_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                g_card_tracking = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            CardButton hit = card_hit_button(pt);
            if (hit != g_card_hover_btn) {
                g_card_hover_btn = hit;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            g_card_tracking = false;
            if (g_card_hover_btn != CARD_BUTTON_NONE) {
                g_card_hover_btn = CARD_BUTTON_NONE;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_NOTIFY: {
            NMTTDISPINFOW *tip = (NMTTDISPINFOW *)lParam;
            if (tip->hdr.hwndFrom == g_hwnd_card_tooltip && tip->hdr.code == TTN_GETDISPINFOW) {
                if (tip->hdr.idFrom == CARD_BUTTON_PIN) {
                    wcscpy(tip->szText, g_card_pinned ? L"取消置顶" : L"置顶");
                } else {
                    wcscpy(tip->szText, L"关闭");
                }
                return 0;
            }
            break;
        }

        case WM_LBUTTONUP: {
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            CardButton hit = card_hit_button(pt);
            if (hit == CARD_BUTTON_COPY) {
                if (g_card_body_raw && g_card_body_raw[0] != L'\0' && !g_card_loading &&
                    clipboard_set_text(hwnd, g_card_body_raw)) {
                    g_card_copied = true;
                    InvalidateRect(hwnd, NULL, FALSE);
                    SetTimer(hwnd, ID_TIMER_COPIED_RESET, 1200, NULL);
                }
            } else if (hit == CARD_BUTTON_PIN) {
                g_card_pinned = !g_card_pinned;
                InvalidateRect(hwnd, NULL, FALSE);
            } else if (hit == CARD_BUTTON_CLOSE) {
                ui_card_hide(true);
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == ID_TIMER_COPIED_RESET) {
                KillTimer(hwnd, ID_TIMER_COPIED_RESET);
                g_card_copied = false;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = (HDC)wParam;
            SetTextColor(hdcEdit, UI_COL_TEXT);
            SetBkColor(hdcEdit, UI_COL_CARD);
            return (LRESULT)g_card_edit_brush;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);

            if (!ui_canvas_ensure(&g_card_cv, hdc, rc.right, rc.bottom)) {
                EndPaint(hwnd, &ps);
                return 0;
            }
            UiCanvas cv = g_card_cv;

            UINT dpi = g_card_dpi ? g_card_dpi : 96;
            ensure_card_fonts(dpi);
            int header_h = dpi_scale(40, dpi);

            ui_canvas_clear(&cv, UI_COL_CARD, 255);
            ui_fill_rect(&cv, (RECT){ 0, 0, rc.right, header_h }, UI_COL_CANVAS, 255);
            ui_fill_rect(&cv, (RECT){ 0, header_h - 1, rc.right, header_h }, UI_COL_DIVIDER, 255);

            RECT title_rc = { dpi_scale(14, dpi), 0, g_btn_copy_rc.left - dpi_scale(8, dpi), header_h };
            ui_draw_text(&cv, g_card_title ? g_card_title : L"译文", title_rc, g_card_title_font, UI_COL_TEXT_SEC,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            paint_card_actions(&cv, dpi);

            BitBlt(hdc, 0, 0, rc.right, rc.bottom, cv.hdc, 0, 0, SRCCOPY);
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ui_card_show(POINT pt, const wchar_t *title, const wchar_t *body, bool is_loading) {
    if (!g_hwnd_popup) return;

    free(g_card_title);
    free(g_card_body_raw);
    g_card_title = gt_wcsdup(title ? title : L"译文");
    g_card_body_raw = gt_wcsdup(body ? body : L"");
    g_card_loading = is_loading;
    g_card_copied = false;
    KillTimer(g_hwnd_popup, ID_TIMER_COPIED_RESET);

    UINT dpi = get_dpi_for_point(pt);
    g_card_dpi = dpi;
    ensure_card_fonts(dpi);
    if (g_hwnd_card_edit && g_card_edit_font) {
        SendMessageW(g_hwnd_card_edit, WM_SETFONT, (WPARAM)g_card_edit_font, FALSE);
    }

    wchar_t *crlf_body = normalize_crlf_alloc(g_card_body_raw);

    int card_w = dpi_scale(390, dpi);
    int pad = dpi_scale(14, dpi);
    int header_h = dpi_scale(40, dpi);
    int text_w = card_w - pad * 2 - dpi_scale(20, dpi);

    HDC hdc = GetDC(g_hwnd_popup);
    HGDIOBJ of = SelectObject(hdc, g_card_edit_font);
    RECT calc = { 0, 0, text_w, 0 };
    DrawTextW(hdc, (crlf_body && crlf_body[0]) ? crlf_body : L" ", -1, &calc,
              DT_LEFT | DT_WORDBREAK | DT_CALCRECT);
    SelectObject(hdc, of);
    ReleaseDC(g_hwnd_popup, hdc);

    int text_h = calc.bottom - calc.top + dpi_scale(14, dpi);
    int min_body = dpi_scale(56, dpi);
    int max_body = dpi_scale(300, dpi);
    bool need_vscroll = false;
    if (text_h < min_body) text_h = min_body;
    if (text_h > max_body) {
        text_h = max_body;
        need_vscroll = true;
    }

    int card_h = header_h + dpi_scale(10, dpi) + text_h + pad;

    if (g_hwnd_card_edit) {
        ShowScrollBar(g_hwnd_card_edit, SB_VERT, need_vscroll ? TRUE : FALSE);
        SetWindowTextW(g_hwnd_card_edit, crlf_body ? crlf_body : L"");
        SendMessageW(g_hwnd_card_edit, EM_SETSEL, (WPARAM)-1, 0);
    }
    free(crlf_body);

    POINT desired = { pt.x + dpi_scale(10, dpi), pt.y + dpi_scale(14, dpi) };
    int x = desired.x, y = desired.y;
    clamp_to_monitor_work_area(desired, card_w, card_h, &x, &y);

    SetWindowPos(g_hwnd_popup, HWND_TOPMOST, x, y, card_w, card_h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    layout_card_controls(g_hwnd_popup);
    InvalidateRect(g_hwnd_popup, NULL, FALSE);
}

void ui_card_hide(bool force) {
    if (!g_hwnd_popup) return;
    if (!force && g_card_pinned) return;
    g_card_pinned = false;
    g_card_copied = false;
    KillTimer(g_hwnd_popup, ID_TIMER_COPIED_RESET);
    if (g_hwnd_card_tooltip) SendMessageW(g_hwnd_card_tooltip, TTM_POP, 0, 0);
    ShowWindow(g_hwnd_popup, SW_HIDE);
    ui_canvas_free(&g_card_cv);
}

bool ui_card_is_visible(void) {
    return g_hwnd_popup && IsWindowVisible(g_hwnd_popup);
}

bool ui_card_is_pinned(void) {
    return g_card_pinned;
}

HWND ui_card_get_hwnd(void) {
    return g_hwnd_popup;
}

/* ---------------- Soft Custom Tray Popup Menu ---------------- */

static const int kTrayCmdIds[TRAY_ITEM_COUNT] = {
    IDM_TOGGLE_TRIPLE_SPACE,
    IDM_TOGGLE_SELECTION,
    IDM_TOGGLE_AUTO_TRANS,
    IDM_OPEN_SETTINGS,
    IDM_OPEN_CONFIG_FILE,
    IDM_EXIT
};

static int layout_tray_menu(UINT dpi, int win_w) {
    int pad_x = dpi_scale(8, dpi);
    int pad_y = dpi_scale(8, dpi);
    int row_h = dpi_scale(34, dpi);
    int gap = dpi_scale(2, dpi);
    int div_h = dpi_scale(9, dpi);
    int y = pad_y;

    for (int i = 0; i < TRAY_ITEM_COUNT; i++) {
        g_tray_item_rc[i] = (RECT){ pad_x, y, win_w - pad_x, y + row_h };
        y += row_h + gap;
        if (kTrayCmdIds[i] == IDM_TOGGLE_AUTO_TRANS) {
            g_tray_div_y[0] = y + div_h / 2 - 1;
            y += div_h;
        } else if (kTrayCmdIds[i] == IDM_OPEN_CONFIG_FILE) {
            g_tray_div_y[1] = y + div_h / 2 - 1;
            y += div_h;
        }
    }
    return y + pad_y - gap;
}

static LRESULT CALLBACK tray_menu_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                ShowWindow(hwnd, SW_HIDE);
                ui_canvas_free(&g_tray_cv);
            }
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                ShowWindow(hwnd, SW_HIDE);
                ui_canvas_free(&g_tray_cv);
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            if (!g_tray_tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                g_tray_tracking = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hov = -1;
            for (int i = 0; i < TRAY_ITEM_COUNT; i++) {
                if (PtInRect(&g_tray_item_rc[i], pt)) {
                    hov = i;
                    break;
                }
            }
            if (hov != g_tray_hover) {
                g_tray_hover = hov;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            g_tray_tracking = false;
            if (g_tray_hover != -1) {
                g_tray_hover = -1;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_LBUTTONUP: {
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int hit = -1;
            for (int i = 0; i < TRAY_ITEM_COUNT; i++) {
                if (PtInRect(&g_tray_item_rc[i], pt)) {
                    hit = i;
                    break;
                }
            }
            if (hit >= 0 && kTrayCmdIds[hit] == IDM_TOGGLE_AUTO_TRANS &&
                !g_tray_cfg.selection_translate_enabled) return 0;
            ShowWindow(hwnd, SW_HIDE);
            ui_canvas_free(&g_tray_cv);
            if (hit >= 0) {
                PostMessageW(g_hwnd_main, WM_COMMAND, MAKEWPARAM(kTrayCmdIds[hit], 0), 0);
            }
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);

            if (!ui_canvas_ensure(&g_tray_cv, hdc, rc.right, rc.bottom)) {
                EndPaint(hwnd, &ps);
                return 0;
            }
            UiCanvas cv = g_tray_cv;

            UINT dpi = get_dpi_for_hwnd(hwnd);
            ensure_tray_fonts(dpi);
            ui_canvas_clear(&cv, UI_COL_CARD, 255);

            int pad_x = dpi_scale(12, dpi);
            ui_fill_rect(&cv, (RECT){ pad_x, g_tray_div_y[0], rc.right - pad_x, g_tray_div_y[0] + 1 }, UI_COL_DIVIDER, 255);
            ui_fill_rect(&cv, (RECT){ pad_x, g_tray_div_y[1], rc.right - pad_x, g_tray_div_y[1] + 1 }, UI_COL_DIVIDER, 255);

            static const wchar_t *kLabels[TRAY_ITEM_COUNT] = {
                L"英文转写",
                L"划词翻译",
                L"划词后自动翻译",
                L"设置",
                L"打开 config.json",
                L"退出"
            };

            for (int i = 0; i < TRAY_ITEM_COUNT; i++) {
                RECT r = g_tray_item_rc[i];
                bool is_auto = (kTrayCmdIds[i] == IDM_TOGGLE_AUTO_TRANS);
                bool disabled = is_auto && !g_tray_cfg.selection_translate_enabled;
                bool hov = (g_tray_hover == i && !disabled);
                bool is_exit = (kTrayCmdIds[i] == IDM_EXIT);

                if (hov) {
                    ui_fill_rrect(&cv, r, (float)dpi_scale(7, dpi),
                                  is_exit ? UI_COL_DANGER_BG : UI_COL_PRIMARY_SOFT, 255);
                }

                COLORREF fg = is_exit ? (hov ? UI_COL_DANGER_FG : UI_COL_TEXT_SEC)
                                      : (hov ? UI_COL_PRIMARY : UI_COL_TEXT);
                if (disabled) fg = UI_COL_TEXT_MUTED;
                int right_pad = (i < 3) ? dpi_scale(46, dpi) : dpi_scale(10, dpi);
                RECT tr = { r.left + dpi_scale(is_auto ? 22 : 10, dpi), r.top, r.right - right_pad, r.bottom };
                ui_draw_text(&cv, kLabels[i], tr, (kTrayCmdIds[i] == IDM_OPEN_SETTINGS) ? g_tray_bold_font : g_tray_font, fg,
                             DT_LEFT | DT_VCENTER | DT_SINGLELINE);

                if (i < 3) {
                    int sw_w = dpi_scale(32, dpi);
                    int sw_h = dpi_scale(18, dpi);
                    RECT sw_rc = {
                        r.right - dpi_scale(10, dpi) - sw_w,
                        r.top + ((r.bottom - r.top) - sw_h) / 2,
                        r.right - dpi_scale(10, dpi),
                        r.top + ((r.bottom - r.top) - sw_h) / 2 + sw_h
                    };
                    bool on = (i == 0) ? g_tray_cfg.triple_space_enabled
                            : is_auto ? g_tray_cfg.selection_auto_translate : g_tray_cfg.selection_translate_enabled;
                    ui_draw_switch(&cv, sw_rc, on, hov, disabled);
                }
            }

            BitBlt(hdc, 0, 0, rc.right, rc.bottom, cv.hdc, 0, 0, SRCCOPY);
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ui_tray_menu_show(POINT pt) {
    if (!g_hwnd_tray_menu) return;
    config_get_snapshot(&g_tray_cfg);
    g_tray_hover = -1;
    g_tray_tracking = false;

    UINT dpi = get_dpi_for_point(pt);
    int w = dpi_scale(246, dpi);
    int h = layout_tray_menu(dpi, w);

    POINT desired = { pt.x, pt.y - h - dpi_scale(6, dpi) };
    int x = desired.x, y = desired.y;
    clamp_to_monitor_work_area(desired, w, h, &x, &y);

    SetWindowPos(g_hwnd_tray_menu, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);
    SetForegroundWindow(g_hwnd_tray_menu);
    InvalidateRect(g_hwnd_tray_menu, NULL, FALSE);
}

void ui_tray_menu_hide(void) {
    if (g_hwnd_tray_menu && IsWindowVisible(g_hwnd_tray_menu)) {
        ShowWindow(g_hwnd_tray_menu, SW_HIDE);
        ui_canvas_free(&g_tray_cv);
    }
}

bool ui_is_popup_window(HWND hwnd) {
    if (!hwnd) return false;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    return (hwnd == g_hwnd_toast || root == g_hwnd_toast ||
            hwnd == g_hwnd_popup || root == g_hwnd_popup ||
            hwnd == g_hwnd_tray_menu || root == g_hwnd_tray_menu);
}

/* ---------------- Init & Shutdown ---------------- */

void ui_popup_init(HINSTANCE hInst, HWND hwndMain) {
    g_hinst = hInst;
    g_hwnd_main = hwndMain;
    g_card_edit_brush = CreateSolidBrush(UI_COL_CARD);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpfnWndProc = toast_wnd_proc;
    wc.lpszClassName = TOAST_CLASS_W;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = card_wnd_proc;
    wc.lpszClassName = CARD_CLASS_W;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = tray_menu_wnd_proc;
    wc.lpszClassName = TRAYMENU_CLASS_W;
    RegisterClassExW(&wc);

    g_hwnd_toast = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        TOAST_CLASS_W, L"", WS_POPUP,
        0, 0, 36, 18, NULL, NULL, hInst, NULL);

    g_hwnd_popup = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        CARD_CLASS_W, L"翻译结果", WS_POPUP | WS_CLIPCHILDREN,
        0, 0, 390, 140, NULL, NULL, hInst, NULL);
    if (g_hwnd_popup) {
        enable_light_rounded_frame(g_hwnd_popup);
        g_hwnd_card_edit = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
            14, 50, 362, 76, g_hwnd_popup, (HMENU)(INT_PTR)ID_CARD_BODY_EDIT, hInst, NULL);
        ShowScrollBar(g_hwnd_card_edit, SB_VERT, FALSE);

        layout_card_controls(g_hwnd_popup);
        g_hwnd_card_tooltip = CreateWindowExW(
            WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            g_hwnd_popup, NULL, hInst, NULL);
        sync_card_tooltip_rects(g_hwnd_popup, TTM_ADDTOOLW);
    }

    g_hwnd_tray_menu = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        TRAYMENU_CLASS_W, L"", WS_POPUP,
        0, 0, 246, 220, NULL, NULL, hInst, NULL);
    if (g_hwnd_tray_menu) {
        enable_light_rounded_frame(g_hwnd_tray_menu);
    }
}

void ui_popup_shutdown(void) {
    ui_dots_hide();
    ui_canvas_free(&g_dots_cv);
    if (g_hwnd_toast) { DestroyWindow(g_hwnd_toast); g_hwnd_toast = NULL; }
    if (g_hwnd_card_tooltip) { DestroyWindow(g_hwnd_card_tooltip); g_hwnd_card_tooltip = NULL; }
    if (g_hwnd_popup) { DestroyWindow(g_hwnd_popup); g_hwnd_popup = NULL; g_hwnd_card_edit = NULL; }
    if (g_hwnd_tray_menu) { DestroyWindow(g_hwnd_tray_menu); g_hwnd_tray_menu = NULL; }

    ui_canvas_free(&g_card_cv);
    ui_canvas_free(&g_tray_cv);
    destroy_card_fonts();
    destroy_tray_fonts();
    if (g_card_edit_brush) { DeleteObject(g_card_edit_brush); g_card_edit_brush = NULL; }

    free(g_card_title); g_card_title = NULL;
    free(g_card_body_raw); g_card_body_raw = NULL;
}
