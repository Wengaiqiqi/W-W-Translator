#include "ui_settings.h"
#include "ui_draw.h"
#include "config.h"
#include "llm_client.h"
#include <dwmapi.h>
#include <process.h>

#define SETTINGS_CLASS_W   L"GT_SettingsWindow"
#define DROPDOWN_CLASS_W   L"GT_SoftDropdownPopup"

enum {
    IDC_EDT_BASE_URL = 1002,
    IDC_EDT_API_KEY,
    IDC_EDT_MODEL,
    IDC_EDT_TIMEOUT_MS,
    IDC_EDT_REWRITE_PROMPT,
    IDC_EDT_TRANSLATE_PROMPT
};

typedef enum {
    HIT_NONE = 0,
    HIT_MINIMIZE,
    HIT_CLOSE,
    HIT_TAB_0,
    HIT_TAB_1,
    HIT_TAB_2,
    HIT_DROPDOWN_PROVIDER,
    HIT_INPUT_BASE_URL,
    HIT_INPUT_API_KEY,
    HIT_BTN_SHOW_KEY,
    HIT_INPUT_MODEL,
    HIT_DROPDOWN_MODEL,
    HIT_BTN_FETCH_MODELS,
    HIT_BTN_TEST_API,
    HIT_SW_TRIPLE_SPACE,
    HIT_BTN_STEP_MINUS,
    HIT_INPUT_TIMEOUT,
    HIT_BTN_STEP_PLUS,
    HIT_SW_SELECTION,
    HIT_SW_AUTO_TRANS,
    HIT_SW_STARTUP,
    HIT_BTN_RESET_PROMPTS,
    HIT_INPUT_REWRITE_PROMPT,
    HIT_INPUT_TRANSLATE_PROMPT,
    HIT_BTN_CLOSE,
    HIT_BTN_SAVE
} HitId;

typedef enum {
    DROPDOWN_NONE,
    DROPDOWN_PROVIDER,
    DROPDOWN_MODELS
} DropdownKind;

typedef struct {
    UINT dpi;
    int win_w;
    int win_h;
    int header_h;
    int sidebar_w;
    int footer_h;

    RECT rc_min;
    RECT rc_close;
    RECT rc_tab[3];

    /* Tab 0 */
    RECT rc_card0;
    RECT rc_provider;
    RECT rc_base_url;
    RECT rc_api_key;
    RECT rc_show_key;
    RECT rc_model;
    RECT rc_model_arrow;
    RECT rc_fetch_models;
    RECT rc_test_btn;

    /* Tab 1 */
    RECT rc_card_rewrite;
    RECT rc_sw_triple;
    RECT rc_step_minus;
    RECT rc_timeout;
    RECT rc_timeout_unit;
    RECT rc_step_plus;
    RECT rc_card_selection;
    RECT rc_sw_sel;
    RECT rc_sw_auto;
    RECT rc_card_startup;
    RECT rc_sw_startup;

    /* Tab 2 */
    RECT rc_card2_a;
    RECT rc_reset_prompts;
    RECT rc_rewrite_box;
    RECT rc_card2_b;
    RECT rc_translate_box;

    /* Footer */
    RECT rc_status;
    RECT rc_btn_close;
    RECT rc_btn_save;
} SettingsLayout;

static void invalidate_hit(HWND hwnd, const SettingsLayout *ly, HitId hit);

static HINSTANCE g_hinst = NULL;
static HWND g_hwnd_main = NULL;
static HWND g_hwnd_settings = NULL;
static HWND g_hwnd_dropdown = NULL;
static SettingsChangedCallback g_on_changed = NULL;

static AppConfig g_draft_cfg;
static bool g_draft_startup_enabled;
static int  g_active_tab = 0;
static bool g_show_key = false;
static bool g_testing_api = false;
static DropdownKind g_dropdown = DROPDOWN_NONE;
static int  g_dropdown_hover = -1;
static int  g_dropdown_first = 0;
static bool g_fetching_models = false;
static unsigned long g_models_revision = 0;
static LlmModelList g_models = {0};
static UiCanvas g_dropdown_cv = {0};

static HitId g_hover_hit = HIT_NONE;
static HitId g_down_hit = HIT_NONE;
static bool  g_tracking_mouse = false;
static HWND  g_focused_edit = NULL;

static wchar_t g_status_text[320];
static int     g_status_kind = 0; /* 0=neutral, 1=success, 2=error, 3=info */

static HFONT  g_f_title = NULL;
static HFONT  g_f_section = NULL;
static HFONT  g_f_body = NULL;
static HFONT  g_f_bold = NULL;
static HFONT  g_f_small = NULL;
static HBRUSH g_br_idle = NULL;
static HBRUSH g_br_focus = NULL;
static HICON  g_icon_big = NULL;
static HICON  g_icon_small = NULL;
static UiCanvas g_settings_cv = {0};
static volatile LONG g_test_api_seq = 0;

typedef struct {
    AppConfig cfg;
    LONG      seq;
} TestApiJobArg;

typedef struct {
    AppConfig cfg;
    unsigned long revision;
    LlmModelList models;
    char *error;
} ModelFetchJob;

static void destroy_fonts(void) {
    if (g_f_title) { DeleteObject(g_f_title); g_f_title = NULL; }
    if (g_f_section) { DeleteObject(g_f_section); g_f_section = NULL; }
    if (g_f_body) { DeleteObject(g_f_body); g_f_body = NULL; }
    if (g_f_bold) { DeleteObject(g_f_bold); g_f_bold = NULL; }
    if (g_f_small) { DeleteObject(g_f_small); g_f_small = NULL; }
}

static void refresh_fonts(UINT dpi) {
    destroy_fonts();
    g_f_title = ui_create_font(dpi, 11, FW_SEMIBOLD);
    g_f_section = ui_create_font(dpi, 10, FW_SEMIBOLD);
    g_f_body = ui_create_font(dpi, 9, FW_NORMAL);
    g_f_bold = ui_create_font(dpi, 9, FW_SEMIBOLD);
    g_f_small = ui_create_font(dpi, 8, FW_NORMAL);
}

static void destroy_resources(void) {
    ui_canvas_free(&g_settings_cv);
    destroy_fonts();
    if (g_br_idle) { DeleteObject(g_br_idle); g_br_idle = NULL; }
    if (g_br_focus) { DeleteObject(g_br_focus); g_br_focus = NULL; }
    if (g_icon_big) { DestroyIcon(g_icon_big); g_icon_big = NULL; }
    if (g_icon_small) { DestroyIcon(g_icon_small); g_icon_small = NULL; }
}

static void init_resources(UINT dpi) {
    destroy_resources();
    refresh_fonts(dpi);
    g_br_idle = CreateSolidBrush(UI_COL_INPUT_BG);
    g_br_focus = CreateSolidBrush(UI_COL_CARD);
}

static void refresh_window_icons(HWND hwnd, UINT dpi) {
    HICON big_icon = ui_create_app_icon(dpi_scale(32, dpi));
    HICON small_icon = ui_create_app_icon(dpi_scale(16, dpi));
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)big_icon);
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small_icon);
    if (g_icon_big) DestroyIcon(g_icon_big);
    if (g_icon_small) DestroyIcon(g_icon_small);
    g_icon_big = big_icon;
    g_icon_small = small_icon;
}

static void set_status(int kind, const wchar_t *msg) {
    g_status_kind = kind;
    wcsncpy(g_status_text, msg ? msg : L"", 319);
    g_status_text[319] = L'\0';
    if (g_hwnd_settings) InvalidateRect(g_hwnd_settings, NULL, FALSE);
}

static wchar_t *to_crlf_wide_from_utf8(const char *utf8) {
    wchar_t *w = utf8_to_wide_alloc(utf8 ? utf8 : "");
    if (!w) return gt_wcsdup(L"");
    size_t len = wcslen(w);
    size_t extra = 0;
    for (size_t i = 0; i < len; i++) {
        if (w[i] == L'\n' && (i == 0 || w[i - 1] != L'\r')) extra++;
    }
    wchar_t *out = (wchar_t *)malloc((len + extra + 1) * sizeof(wchar_t));
    if (!out) {
        free(w);
        return NULL;
    }
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (w[i] == L'\n' && (i == 0 || w[i - 1] != L'\r')) out[j++] = L'\r';
        out[j++] = w[i];
    }
    out[j] = L'\0';
    free(w);
    return out;
}

static bool read_edit_utf8(HWND parent, int id, char *out, size_t out_cap) {
    HWND ctrl = GetDlgItem(parent, id);
    if (!ctrl || !out || out_cap == 0) return false;
    int wlen = GetWindowTextLengthW(ctrl);
    wchar_t *wbuf = (wchar_t *)malloc(((size_t)wlen + 2) * sizeof(wchar_t));
    if (!wbuf) return false;
    GetWindowTextW(ctrl, wbuf, wlen + 1);
    size_t r = 0, w = 0;
    while (wbuf[r]) {
        if (wbuf[r] != L'\r') wbuf[w++] = wbuf[r];
        r++;
    }
    wbuf[w] = L'\0';
    char *u8 = wide_to_utf8_alloc(wbuf);
    free(wbuf);
    if (!u8) return false;
    safe_strcpy(out, out_cap, u8);
    free(u8);
    return true;
}

static void write_edit_utf8(HWND parent, int id, const char *utf8, bool crlf) {
    HWND ctrl = GetDlgItem(parent, id);
    if (!ctrl) return;
    wchar_t *w = crlf ? to_crlf_wide_from_utf8(utf8) : utf8_to_wide_alloc(utf8 ? utf8 : "");
    if (w) {
        SetWindowTextW(ctrl, w);
        free(w);
    }
}

static void sync_visible_edits_to_draft(HWND hwnd) {
    if (!hwnd) return;
    if (g_active_tab == 0) {
        read_edit_utf8(hwnd, IDC_EDT_BASE_URL, g_draft_cfg.api_base_url, sizeof(g_draft_cfg.api_base_url));
        read_edit_utf8(hwnd, IDC_EDT_API_KEY, g_draft_cfg.api_key, sizeof(g_draft_cfg.api_key));
        read_edit_utf8(hwnd, IDC_EDT_MODEL, g_draft_cfg.model, sizeof(g_draft_cfg.model));
    } else if (g_active_tab == 1) {
        char buf[32] = {0};
        read_edit_utf8(hwnd, IDC_EDT_TIMEOUT_MS, buf, sizeof(buf));
        int t = atoi(buf);
        if (t > 0) {
            if (t < 120) t = 120;
            if (t > 450) t = 450;
            g_draft_cfg.triple_space_timeout_ms = t;
        }
    } else if (g_active_tab == 2) {
        read_edit_utf8(hwnd, IDC_EDT_REWRITE_PROMPT, g_draft_cfg.rewrite_prompt, sizeof(g_draft_cfg.rewrite_prompt));
        read_edit_utf8(hwnd, IDC_EDT_TRANSLATE_PROMPT, g_draft_cfg.translate_prompt, sizeof(g_draft_cfg.translate_prompt));
    }
}

static void sync_draft_to_all_edits(HWND hwnd) {
    if (!hwnd) return;
    write_edit_utf8(hwnd, IDC_EDT_BASE_URL, g_draft_cfg.api_base_url, false);
    write_edit_utf8(hwnd, IDC_EDT_API_KEY, g_draft_cfg.api_key, false);
    write_edit_utf8(hwnd, IDC_EDT_MODEL, g_draft_cfg.model, false);

    char tbuf[32];
    snprintf(tbuf, sizeof(tbuf), "%d", g_draft_cfg.triple_space_timeout_ms);
    write_edit_utf8(hwnd, IDC_EDT_TIMEOUT_MS, tbuf, false);

    write_edit_utf8(hwnd, IDC_EDT_REWRITE_PROMPT, g_draft_cfg.rewrite_prompt, true);
    write_edit_utf8(hwnd, IDC_EDT_TRANSLATE_PROMPT, g_draft_cfg.translate_prompt, true);
}

static void compute_layout(HWND hwnd, SettingsLayout *ly) {
    memset(ly, 0, sizeof(*ly));
    RECT cr;
    GetClientRect(hwnd, &cr);
    UINT dpi = get_dpi_for_hwnd(hwnd);
    ly->dpi = dpi;
    ly->win_w = cr.right;
    ly->win_h = cr.bottom;
    ly->header_h = dpi_scale(48, dpi);
    ly->sidebar_w = dpi_scale(186, dpi);
    ly->footer_h = dpi_scale(58, dpi);

    int btn_sz = dpi_scale(30, dpi);
    int btn_y = (ly->header_h - btn_sz) / 2;
    ly->rc_close.right = ly->win_w - dpi_scale(12, dpi);
    ly->rc_close.left = ly->rc_close.right - btn_sz;
    ly->rc_close.top = btn_y;
    ly->rc_close.bottom = btn_y + btn_sz;

    ly->rc_min.right = ly->rc_close.left - dpi_scale(6, dpi);
    ly->rc_min.left = ly->rc_min.right - btn_sz;
    ly->rc_min.top = btn_y;
    ly->rc_min.bottom = btn_y + btn_sz;

    int nav_x = dpi_scale(14, dpi);
    int nav_w = ly->sidebar_w - nav_x * 2;
    int nav_h = dpi_scale(38, dpi);
    int nav_y = dpi_scale(92, dpi);
    for (int i = 0; i < 3; i++) {
        ly->rc_tab[i].left = nav_x;
        ly->rc_tab[i].right = nav_x + nav_w;
        ly->rc_tab[i].top = nav_y + i * (nav_h + dpi_scale(6, dpi));
        ly->rc_tab[i].bottom = ly->rc_tab[i].top + nav_h;
    }

    int cx = ly->sidebar_w + dpi_scale(22, dpi);
    int cw = ly->win_w - cx - dpi_scale(22, dpi);
    int cy = ly->header_h + dpi_scale(16, dpi);
    int content_bottom = ly->win_h - ly->footer_h - dpi_scale(14, dpi);

    /* Tab 0 */
    int pad = dpi_scale(20, dpi);
    int ih = dpi_scale(38, dpi);
    ly->rc_card0.left = cx;
    ly->rc_card0.right = cx + cw;
    ly->rc_card0.top = cy;
    ly->rc_card0.bottom = content_bottom;

    int ix = cx + pad;
    int iw = cw - pad * 2;
    int y0 = cy + dpi_scale(44, dpi);
    ly->rc_provider = (RECT){ ix, y0, ix + iw, y0 + ih };

    int y1 = y0 + ih + dpi_scale(34, dpi);
    ly->rc_base_url = (RECT){ ix, y1, ix + iw, y1 + ih };

    int y2 = y1 + ih + dpi_scale(34, dpi);
    ly->rc_api_key = (RECT){ ix, y2, ix + iw, y2 + ih };
    ly->rc_show_key = (RECT){
        ix + iw - dpi_scale(54, dpi), y2 + dpi_scale(6, dpi),
        ix + iw - dpi_scale(7, dpi), y2 + ih - dpi_scale(6, dpi)
    };

    int y3 = y2 + ih + dpi_scale(34, dpi);
    int fetch_w = dpi_scale(96, dpi);
    ly->rc_model = (RECT){ ix, y3, ix + iw - fetch_w - dpi_scale(10, dpi), y3 + ih };
    ly->rc_model_arrow = (RECT){ ly->rc_model.right - dpi_scale(32, dpi), y3, ly->rc_model.right, y3 + ih };
    ly->rc_fetch_models = (RECT){ ly->rc_model.right + dpi_scale(10, dpi), y3, ix + iw, y3 + ih };
    int test_y = ly->rc_model.bottom + dpi_scale(16, dpi);
    ly->rc_test_btn = (RECT){ ix + iw - dpi_scale(122, dpi), test_y, ix + iw, test_y + ih };

    /* Tab 1 */
    int sw_w = dpi_scale(44, dpi);
    int sw_h = dpi_scale(24, dpi);
    int group_row_h = dpi_scale(56, dpi);
    int control_right = cx + cw - pad;
    int sw_x = control_right - sw_w;
    int sw_y = cy + (group_row_h - sw_h) / 2;
    ly->rc_card_rewrite = (RECT){ cx, cy, cx + cw, cy + group_row_h };
    ly->rc_sw_triple = (RECT){ sw_x, sw_y, control_right, sw_y + sw_h };

    int selection_y = ly->rc_card_rewrite.bottom + dpi_scale(14, dpi);
    int selection_h = dpi_scale(76, dpi);
    ly->rc_card_selection = (RECT){ cx, selection_y, cx + cw, selection_y + selection_h + group_row_h };
    sw_y = selection_y + (selection_h - sw_h) / 2;
    ly->rc_sw_sel = (RECT){ sw_x, sw_y, control_right, sw_y + sw_h };
    sw_y = selection_y + selection_h + (group_row_h - sw_h) / 2;
    ly->rc_sw_auto = (RECT){ sw_x, sw_y, control_right, sw_y + sw_h };

    int step_h = dpi_scale(32, dpi);
    int step_y = ly->rc_card_selection.bottom + dpi_scale(20, dpi);
    int step_btn_w = dpi_scale(32, dpi);
    int step_box_w = dpi_scale(76, dpi);
    ly->rc_step_plus = (RECT){ control_right - step_btn_w, step_y, control_right, step_y + step_h };
    ly->rc_timeout = (RECT){ ly->rc_step_plus.left - dpi_scale(6, dpi) - step_box_w, step_y,
                             ly->rc_step_plus.left - dpi_scale(6, dpi), step_y + step_h };
    ly->rc_timeout_unit = (RECT){ ly->rc_timeout.right - dpi_scale(30, dpi), step_y,
                                 ly->rc_timeout.right - dpi_scale(8, dpi), step_y + step_h };
    ly->rc_step_minus = (RECT){ ly->rc_timeout.left - dpi_scale(6, dpi) - step_btn_w, step_y,
                                ly->rc_timeout.left - dpi_scale(6, dpi), step_y + step_h };

    int startup_y = ly->rc_timeout.bottom + dpi_scale(20, dpi);
    ly->rc_card_startup = (RECT){ cx, startup_y, cx + cw, startup_y + group_row_h };
    sw_y = startup_y + (group_row_h - sw_h) / 2;
    ly->rc_sw_startup = (RECT){ sw_x, sw_y, control_right, sw_y + sw_h };

    /* Tab 2 */
    int card2_h = (content_bottom - cy - dpi_scale(14, dpi)) / 2;
    ly->rc_card2_a = (RECT){ cx, cy, cx + cw, cy + card2_h };
    int reset_right = ly->rc_min.left - dpi_scale(16, dpi);
    ly->rc_reset_prompts = (RECT){ reset_right - dpi_scale(110, dpi), dpi_scale(10, dpi),
                                   reset_right, ly->header_h - dpi_scale(10, dpi) };
    ly->rc_rewrite_box = (RECT){
        ix, cy + dpi_scale(48, dpi),
        ix + iw, ly->rc_card2_a.bottom - dpi_scale(16, dpi)
    };

    int c2b_y = ly->rc_card2_a.bottom + dpi_scale(14, dpi);
    ly->rc_card2_b = (RECT){ cx, c2b_y, cx + cw, content_bottom };
    ly->rc_translate_box = (RECT){
        ix, c2b_y + dpi_scale(48, dpi),
        ix + iw, ly->rc_card2_b.bottom - dpi_scale(16, dpi)
    };

    /* Footer */
    int foot_y = ly->win_h - ly->footer_h;
    int fbtn_h = dpi_scale(34, dpi);
    int fbtn_y = foot_y + (ly->footer_h - fbtn_h) / 2;
    int save_w = dpi_scale(96, dpi);
    int close_w = dpi_scale(74, dpi);
    ly->rc_btn_save = (RECT){
        ly->win_w - dpi_scale(22, dpi) - save_w, fbtn_y,
        ly->win_w - dpi_scale(22, dpi), fbtn_y + fbtn_h
    };
    ly->rc_btn_close = (RECT){
        ly->rc_btn_save.left - dpi_scale(10, dpi) - close_w, fbtn_y,
        ly->rc_btn_save.left - dpi_scale(10, dpi), fbtn_y + fbtn_h
    };
    ly->rc_status = (RECT){
        cx, fbtn_y + dpi_scale(2, dpi),
        ly->rc_btn_close.left - dpi_scale(12, dpi), fbtn_y + fbtn_h - dpi_scale(2, dpi)
    };
}

static void position_edit_in_box(HWND edit, RECT box, UINT dpi, int right_reserved, bool multiline, bool show) {
    if (!edit) return;
    if (!show) {
        ShowWindow(edit, SW_HIDE);
        return;
    }
    int px = dpi_scale(12, dpi);
    int py = dpi_scale(8, dpi);
    int w = (box.right - box.left) - px * 2 - right_reserved;
    if (w < 20) w = 20;

    if (multiline) {
        int h = (box.bottom - box.top) - py * 2;
        if (h < 20) h = 20;
        MoveWindow(edit, box.left + px, box.top + py, w, h, TRUE);
    } else {
        int eh = dpi_scale(18, dpi);
        int ey = box.top + ((box.bottom - box.top) - eh) / 2;
        MoveWindow(edit, box.left + px, ey, w, eh, TRUE);
    }
    ShowWindow(edit, SW_SHOW);
}

static void layout_child_edits(HWND hwnd) {
    SettingsLayout ly;
    compute_layout(hwnd, &ly);
    UINT dpi = ly.dpi;

    position_edit_in_box(GetDlgItem(hwnd, IDC_EDT_BASE_URL), ly.rc_base_url, dpi, 0, false, g_active_tab == 0);
    position_edit_in_box(GetDlgItem(hwnd, IDC_EDT_API_KEY), ly.rc_api_key, dpi, dpi_scale(54, dpi), false, g_active_tab == 0);
    position_edit_in_box(GetDlgItem(hwnd, IDC_EDT_MODEL), ly.rc_model, dpi, dpi_scale(24, dpi), false, g_active_tab == 0);

    position_edit_in_box(GetDlgItem(hwnd, IDC_EDT_TIMEOUT_MS), ly.rc_timeout, dpi, dpi_scale(26, dpi), false, g_active_tab == 1);

    position_edit_in_box(GetDlgItem(hwnd, IDC_EDT_REWRITE_PROMPT), ly.rc_rewrite_box, dpi, 0, true, g_active_tab == 2);
    position_edit_in_box(GetDlgItem(hwnd, IDC_EDT_TRANSLATE_PROMPT), ly.rc_translate_box, dpi, 0, true, g_active_tab == 2);
}

/* ---------------- Layered Soft Dropdown Popover ---------------- */

typedef struct {
    UINT dpi;
    int shadow;
    int padding;
    int row_height;
    int pitch;
    int visible_rows;
    POINT origin;
    RECT card;
} DropdownLayout;

static DropdownLayout g_dropdown_layout;

static int dropdown_count(void) {
    return g_dropdown == DROPDOWN_PROVIDER ? 2 : (int)g_models.count;
}

static void layout_dropdown(void) {
    SettingsLayout settings;
    compute_layout(g_hwnd_settings, &settings);
    DropdownLayout *ly = &g_dropdown_layout;
    ly->dpi = settings.dpi;
    ly->shadow = dpi_scale(12, ly->dpi);
    ly->padding = dpi_scale(6, ly->dpi);
    ly->row_height = dpi_scale(g_dropdown == DROPDOWN_PROVIDER ? 44 : 32, ly->dpi);
    ly->pitch = ly->row_height + dpi_scale(2, ly->dpi);
    RECT anchor = g_dropdown == DROPDOWN_PROVIDER ? settings.rc_provider : settings.rc_model;
    int offset = dpi_scale(6, ly->dpi);
    POINT below = { anchor.left, anchor.bottom + offset };
    POINT above = { anchor.left, anchor.top - offset };
    ClientToScreen(g_hwnd_settings, &below);
    ClientToScreen(g_hwnd_settings, &above);

    MONITORINFO monitor = {0};
    monitor.cbSize = sizeof(monitor);
    RECT work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (GetMonitorInfoW(MonitorFromPoint(below, MONITOR_DEFAULTTONEAREST), &monitor)) work = monitor.rcWork;

    int space_below = work.bottom - below.y - ly->shadow;
    int space_above = above.y - work.top - ly->shadow;
    int rows = dropdown_count();
    if (rows > 7) rows = 7;
    int wanted_height = ly->padding * 2 + (rows - 1) * ly->pitch + ly->row_height;
    bool open_above = wanted_height > space_below && space_above > space_below;
    int available = open_above ? space_above : space_below;
    while (rows > 1 && wanted_height > available) {
        rows--;
        wanted_height -= ly->pitch;
    }
    ly->visible_rows = rows;
    int card_width = anchor.right - anchor.left;
    ly->card = (RECT){ ly->shadow, ly->shadow, ly->shadow + card_width, ly->shadow + wanted_height };
    ly->origin = (POINT){ below.x - ly->shadow, (open_above ? above.y - wanted_height : below.y) - ly->shadow };
}

static void render_dropdown_layered(void) {
    const DropdownLayout *ly = &g_dropdown_layout;
    UINT dpi = ly->dpi;
    RECT card = ly->card;
    int win_w = card.right + ly->shadow;
    int win_h = card.bottom + ly->shadow;
    if (!ui_canvas_ensure(&g_dropdown_cv, NULL, win_w, win_h)) return;
    UiCanvas *cv = &g_dropdown_cv;
    ui_canvas_clear(cv, RGB(0, 0, 0), 0);
    float radius = (float)dpi_scale(10, dpi);
    ui_shadow_rrect(cv, card, radius, (float)dpi_scale(10, dpi), dpi_scale(3, dpi), RGB(15, 23, 42), 38);
    ui_fill_rrect(cv, card, radius, UI_COL_CARD, 255);
    ui_stroke_rrect(cv, card, radius, 1.0f, UI_COL_CARD_BORDER, 255);

    static const wchar_t *kNames[] = { L"OpenAI 兼容协议", L"Anthropic 兼容协议" };
    static const wchar_t *kPaths[] = { L"/v1/chat/completions  (OpenAI / DeepSeek / Ollama)", L"/v1/messages  (Claude / 兼容中转)" };
    bool provider = g_dropdown == DROPDOWN_PROVIDER;
    for (int i = 0; i < ly->visible_rows; i++) {
        int index = g_dropdown_first + i;
        int row_y = card.top + ly->padding + i * ly->pitch;
        RECT row = { card.left + ly->padding, row_y, card.right - ly->padding, row_y + ly->row_height };
        bool selected = provider ? (int)g_draft_cfg.provider == index : strcmp(g_draft_cfg.model, g_models.ids[index]) == 0;
        if (g_dropdown_hover == index || selected) {
            ui_fill_rrect(cv, row, (float)dpi_scale(7, dpi),
                          g_dropdown_hover == index ? UI_COL_PRIMARY_SOFT : UI_COL_CANVAS, 255);
        }

        RECT label = { row.left + dpi_scale(12, dpi), row.top, row.right - dpi_scale(32, dpi), row.bottom };
        const wchar_t *text;
        wchar_t model[128] = {0};
        if (provider) {
            label.top += dpi_scale(5, dpi);
            label.bottom = row.top + dpi_scale(24, dpi);
            text = kNames[index];
            RECT detail = { label.left, row.top + dpi_scale(23, dpi), label.right, row.bottom - dpi_scale(4, dpi) };
            ui_draw_text(cv, kPaths[index], detail, g_f_small, UI_COL_TEXT_MUTED, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        } else {
            MultiByteToWideChar(CP_UTF8, 0, g_models.ids[index], -1, model, ARRAYSIZE(model));
            text = model;
        }
        ui_draw_text(cv, text, label, selected ? g_f_bold : g_f_body,
                     selected ? UI_COL_PRIMARY : UI_COL_TEXT,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (selected) {
            ui_draw_check(cv, row.right - dpi_scale(18, dpi), (row.top + row.bottom) / 2,
                          (float)dpi / 96.0f, UI_COL_PRIMARY);
        }
    }

    int count = dropdown_count();
    if (count > ly->visible_rows) {
        int track = card.bottom - card.top - ly->padding * 2;
        int size = MulDiv(track, ly->visible_rows, count);
        if (size < dpi_scale(12, dpi)) size = dpi_scale(12, dpi);
        int top = card.top + ly->padding + MulDiv(track - size, g_dropdown_first, count - ly->visible_rows);
        RECT thumb = { card.right - dpi_scale(5, dpi), top, card.right - dpi_scale(3, dpi), top + size };
        ui_fill_rrect(cv, thumb, (float)dpi_scale(1, dpi), UI_COL_INPUT_HOVER, 255);
    }

    RECT inner = { card.left + dpi_scale(4, dpi), card.top + dpi_scale(4, dpi),
                   card.right - dpi_scale(4, dpi), card.bottom - dpi_scale(4, dpi) };
    ui_canvas_force_alpha_rect(cv, inner, 255);
    ui_canvas_premultiply(cv);

    HDC screen = GetDC(NULL);
    POINT source = {0, 0}, destination = ly->origin;
    SIZE size = {win_w, win_h};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_hwnd_dropdown, screen, &destination, &size, cv->hdc, &source, 0, &blend, ULW_ALPHA);
    ReleaseDC(NULL, screen);
}

static void invalidate_dropdown_anchor(DropdownKind kind) {
    if (!g_hwnd_settings || g_active_tab != 0) return;
    SettingsLayout layout;
    compute_layout(g_hwnd_settings, &layout);
    invalidate_hit(g_hwnd_settings, &layout,
                   kind == DROPDOWN_MODELS ? HIT_DROPDOWN_MODEL : HIT_DROPDOWN_PROVIDER);
}

static void dropdown_close(void) {
    if (g_dropdown == DROPDOWN_NONE) return;
    DropdownKind previous = g_dropdown;
    g_dropdown = DROPDOWN_NONE;
    g_dropdown_hover = -1;
    ShowWindow(g_hwnd_dropdown, SW_HIDE);
    ui_canvas_free(&g_dropdown_cv);
    invalidate_dropdown_anchor(previous);
}

static void forget_models(void) {
    if (g_dropdown == DROPDOWN_MODELS) dropdown_close();
    g_models_revision++;
    if (!g_models.count) return;
    llm_model_list_free(&g_models);
    invalidate_dropdown_anchor(DROPDOWN_MODELS);
}

static void dropdown_open(DropdownKind kind) {
    if (!g_hwnd_dropdown || !g_hwnd_settings || (kind == DROPDOWN_MODELS && !g_models.count)) return;
    dropdown_close();
    sync_visible_edits_to_draft(g_hwnd_settings);
    g_dropdown = kind;
    g_dropdown_first = 0;
    g_dropdown_hover = kind == DROPDOWN_PROVIDER ? (int)g_draft_cfg.provider : -1;
    layout_dropdown();
    if (kind == DROPDOWN_MODELS) {
        for (size_t i = 0; i < g_models.count; i++) {
            if (strcmp(g_models.ids[i], g_draft_cfg.model) == 0) {
                g_dropdown_hover = (int)i;
                if ((int)i >= g_dropdown_layout.visible_rows) {
                    g_dropdown_first = (int)i - g_dropdown_layout.visible_rows + 1;
                }
                break;
            }
        }
    }
    render_dropdown_layered();
    SetWindowPos(g_hwnd_dropdown, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    invalidate_dropdown_anchor(kind);
}

static int dropdown_hit_row(POINT pt) {
    const DropdownLayout *ly = &g_dropdown_layout;
    int y = pt.y - ly->card.top - ly->padding;
    if (g_dropdown == DROPDOWN_NONE || pt.x < ly->card.left + ly->padding ||
        pt.x >= ly->card.right - ly->padding || y < 0 || y % ly->pitch >= ly->row_height) return -1;
    int row = y / ly->pitch;
    return row < ly->visible_rows ? g_dropdown_first + row : -1;
}

static void dropdown_select(int row) {
    if (row < 0 || row >= dropdown_count()) return;
    DropdownKind kind = g_dropdown;
    dropdown_close();
    if (kind == DROPDOWN_MODELS) {
        safe_strcpy(g_draft_cfg.model, sizeof(g_draft_cfg.model), g_models.ids[row]);
        write_edit_utf8(g_hwnd_settings, IDC_EDT_MODEL, g_draft_cfg.model, false);
        return;
    }

    ProviderType old_prov = g_draft_cfg.provider;
    ProviderType new_prov = row == 1 ? PROVIDER_ANTHROPIC : PROVIDER_OPENAI;
    if (new_prov == old_prov) return;
    forget_models();
    const char *old_url = old_prov == PROVIDER_ANTHROPIC ? GT_DEFAULT_ANTHROPIC_BASE_URL : GT_DEFAULT_OPENAI_BASE_URL;
    const char *new_url = new_prov == PROVIDER_ANTHROPIC ? GT_DEFAULT_ANTHROPIC_BASE_URL : GT_DEFAULT_OPENAI_BASE_URL;
    if (!g_draft_cfg.api_base_url[0] || strcmp(g_draft_cfg.api_base_url, old_url) == 0) {
        safe_strcpy(g_draft_cfg.api_base_url, sizeof(g_draft_cfg.api_base_url), new_url);
    }
    const char *old_model = old_prov == PROVIDER_ANTHROPIC ? GT_DEFAULT_ANTHROPIC_MODEL : GT_DEFAULT_OPENAI_MODEL;
    const char *new_model = new_prov == PROVIDER_ANTHROPIC ? GT_DEFAULT_ANTHROPIC_MODEL : GT_DEFAULT_OPENAI_MODEL;
    if (!g_draft_cfg.model[0] || strcmp(g_draft_cfg.model, old_model) == 0) {
        safe_strcpy(g_draft_cfg.model, sizeof(g_draft_cfg.model), new_model);
    }
    g_draft_cfg.provider = new_prov;
    sync_draft_to_all_edits(g_hwnd_settings);
}

static bool scroll_models(short delta) {
    if (g_dropdown != DROPDOWN_MODELS) return false;
    int first = g_dropdown_first - delta / WHEEL_DELTA * 3;
    int last = dropdown_count() - g_dropdown_layout.visible_rows;
    if (first < 0) first = 0;
    if (first > last) first = last;
    if (first != g_dropdown_first) {
        g_dropdown_first = first;
        g_dropdown_hover = -1;
        render_dropdown_layered();
    }
    return true;
}

static LRESULT CALLBACK dropdown_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_ERASEBKGND: return 1;
        case WM_MOUSEWHEEL:
            if (scroll_models(GET_WHEEL_DELTA_WPARAM(wParam))) return 0;
            break;
        case WM_MOUSEMOVE: {
            POINT point = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            int row = dropdown_hit_row(point);
            if (row != g_dropdown_hover) {
                g_dropdown_hover = row;
                render_dropdown_layered();
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT point = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            dropdown_select(dropdown_hit_row(point));
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/* ---------------- Painting Helpers ---------------- */

static void draw_input_shell(UiCanvas *cv, RECT r, UINT dpi, bool focused, bool hovered, bool active_bg_white) {
    float rad = (float)dpi_scale(8, dpi);
    if (focused) {
        ui_glow_rrect(cv, r, rad, (float)dpi_scale(4, dpi), UI_COL_PRIMARY, 42);
    }
    COLORREF bg = (focused || active_bg_white) ? UI_COL_CARD : UI_COL_INPUT_BG;
    COLORREF bd = focused ? UI_COL_PRIMARY : (hovered ? UI_COL_INPUT_HOVER : UI_COL_INPUT_BORDER);
    ui_fill_rrect(cv, r, rad, bg, 255);
    ui_stroke_rrect(cv, r, rad, focused ? 1.4f : 1.0f, bd, 255);
}

static void draw_soft_button(UiCanvas *cv, RECT r, UINT dpi, const wchar_t *label,
                             bool primary, bool hovered, bool disabled) {
    float rad = (float)dpi_scale(8, dpi);
    if (primary) {
        COLORREF bg = disabled ? UI_COL_INPUT_HOVER : (hovered ? UI_COL_PRIMARY_HOVER : UI_COL_PRIMARY);
        ui_fill_rrect(cv, r, rad, bg, 255);
        ui_draw_text(cv, label, r, g_f_bold, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        COLORREF bg = hovered && !disabled ? UI_COL_CANVAS : UI_COL_CARD;
        COLORREF bd = hovered && !disabled ? UI_COL_INPUT_HOVER : UI_COL_INPUT_BORDER;
        COLORREF fg = disabled ? UI_COL_TEXT_MUTED : UI_COL_TEXT_SEC;
        ui_fill_rrect(cv, r, rad, bg, 255);
        ui_stroke_rrect(cv, r, rad, 1.0f, bd, 255);
        ui_draw_text(cv, label, r, g_f_body, fg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

static void paint_settings(HWND hwnd, HDC hdc_out, const RECT *damage) {
    SettingsLayout ly;
    compute_layout(hwnd, &ly);
    if (ly.win_w <= 0 || ly.win_h <= 0) return;

    bool resized = g_settings_cv.w != ly.win_w || g_settings_cv.h != ly.win_h;
    if (!ui_canvas_ensure(&g_settings_cv, hdc_out, ly.win_w, ly.win_h)) return;
    UiCanvas cv = g_settings_cv;
    ui_canvas_clip(&cv, resized ? NULL : damage);
    if (IsRectEmpty(&cv.clip)) return;
    UINT dpi = ly.dpi;

    /* Canvas & Sidebar */
    ui_canvas_clear(&cv, UI_COL_CANVAS, 255);
    RECT sb_rc = { 0, 0, ly.sidebar_w, ly.win_h };
    ui_fill_rect(&cv, sb_rc, UI_COL_SIDEBAR, 255);

    /* Right side header */
    RECT hdr_rc = { ly.sidebar_w, 0, ly.win_w, ly.header_h };
    ui_fill_rect(&cv, hdr_rc, UI_COL_CARD, 255);

    /* Right side footer */
    RECT foot_rc = { ly.sidebar_w, ly.win_h - ly.footer_h, ly.win_w, ly.win_h };
    ui_fill_rect(&cv, foot_rc, UI_COL_CARD, 255);

    /* Hairlines */
    ui_fill_rect(&cv, (RECT){ ly.sidebar_w, 0, ly.sidebar_w + 1, ly.win_h }, UI_COL_DIVIDER, 255);
    ui_fill_rect(&cv, (RECT){ ly.sidebar_w + 1, ly.header_h - 1, ly.win_w, ly.header_h }, UI_COL_DIVIDER, 255);
    ui_fill_rect(&cv, (RECT){ ly.sidebar_w + 1, ly.win_h - ly.footer_h, ly.win_w, ly.win_h - ly.footer_h + 1 }, UI_COL_DIVIDER, 255);

    /* Sidebar Brand */
    int logo_sz = dpi_scale(32, dpi);
    RECT logo_rc = { dpi_scale(16, dpi), dpi_scale(22, dpi), dpi_scale(16, dpi) + logo_sz, dpi_scale(22, dpi) + logo_sz };
    DrawIconEx(cv.hdc, logo_rc.left, logo_rc.top, g_icon_big, logo_sz, logo_sz, 0, NULL, DI_NORMAL);
    RECT brand_t = { logo_rc.right + dpi_scale(10, dpi), logo_rc.top, ly.sidebar_w - dpi_scale(8, dpi), logo_rc.bottom };
    ui_draw_text(&cv, GT_APP_NAME_W, brand_t, g_f_title, UI_COL_TEXT,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    /* Sidebar Nav Items */
    static const wchar_t *kTabs[3] = { L"模型与接口", L"触发与交互", L"提示词模板" };
    for (int i = 0; i < 3; i++) {
        HitId tid = (HitId)(HIT_TAB_0 + i);
        bool active = (g_active_tab == i);
        bool hov = (g_hover_hit == tid);
        RECT tr = ly.rc_tab[i];
        if (active) {
            ui_fill_rrect(&cv, tr, (float)dpi_scale(8, dpi), UI_COL_CARD, 255);
            ui_stroke_rrect(&cv, tr, (float)dpi_scale(8, dpi), 1.0f, UI_COL_CARD_BORDER, 255);
            RECT ind = { tr.left + dpi_scale(4, dpi), tr.top + dpi_scale(9, dpi), tr.left + dpi_scale(7, dpi), tr.bottom - dpi_scale(9, dpi) };
            ui_fill_rrect(&cv, ind, 1.5f, UI_COL_PRIMARY, 255);
        } else if (hov) {
            ui_fill_rrect(&cv, tr, (float)dpi_scale(8, dpi), RGB(230, 235, 243), 255);
        }
        RECT tlbl = { tr.left + dpi_scale(16, dpi), tr.top, tr.right - dpi_scale(8, dpi), tr.bottom };
        ui_draw_text(&cv, kTabs[i], tlbl, active ? g_f_bold : g_f_body,
                     active ? UI_COL_PRIMARY : UI_COL_TEXT_SEC, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    /* Header Title & Caption Controls */
    RECT hdr_title = { ly.sidebar_w + dpi_scale(22, dpi), 0, ly.rc_min.left - dpi_scale(10, dpi), ly.header_h };
    ui_draw_text(&cv, L"设置", hdr_title, g_f_section, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_active_tab == 2) {
        draw_soft_button(&cv, ly.rc_reset_prompts, dpi, L"恢复全部默认",
                         false, g_hover_hit == HIT_BTN_RESET_PROMPTS, false);
    }

    if (g_hover_hit == HIT_MINIMIZE) {
        ui_fill_rrect(&cv, ly.rc_min, (float)dpi_scale(6, dpi), UI_COL_CANVAS, 255);
    }
    ui_draw_min_bar(&cv, (ly.rc_min.left + ly.rc_min.right) / 2, (ly.rc_min.top + ly.rc_min.bottom) / 2,
                    (float)dpi_scale(5, dpi), UI_COL_TEXT_SEC);

    if (g_hover_hit == HIT_CLOSE) {
        ui_fill_rrect(&cv, ly.rc_close, (float)dpi_scale(6, dpi), UI_COL_DANGER_BG, 255);
    }
    ui_draw_close_x(&cv, (ly.rc_close.left + ly.rc_close.right) / 2, (ly.rc_close.top + ly.rc_close.bottom) / 2,
                    (float)dpi_scale(4, dpi), (g_hover_hit == HIT_CLOSE) ? UI_COL_DANGER_FG : UI_COL_TEXT_SEC);

    /* Content Pages */
    float card_rad = (float)dpi_scale(12, dpi);
    int pad = dpi_scale(20, dpi);

    if (g_active_tab == 0) {
        ui_shadow_rrect(&cv, ly.rc_card0, card_rad, (float)dpi_scale(6, dpi), dpi_scale(2, dpi), RGB(15, 23, 42), 14);
        ui_fill_rrect(&cv, ly.rc_card0, card_rad, UI_COL_CARD, 255);
        ui_stroke_rrect(&cv, ly.rc_card0, card_rad, 1.0f, UI_COL_CARD_BORDER, 255);

        int lx = ly.rc_card0.left + pad;
        int rx = ly.rc_card0.right - pad;
        ui_draw_text(&cv, L"接口协议", (RECT){ lx, ly.rc_provider.top - dpi_scale(22, dpi), rx, ly.rc_provider.top - dpi_scale(4, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        bool provider_open = g_dropdown == DROPDOWN_PROVIDER;
        draw_input_shell(&cv, ly.rc_provider, dpi, provider_open, g_hover_hit == HIT_DROPDOWN_PROVIDER, true);
        const wchar_t *prov_txt = (g_draft_cfg.provider == PROVIDER_ANTHROPIC)
                                ? L"Anthropic 兼容协议   (/v1/messages)"
                                : L"OpenAI 兼容协议   (/v1/chat/completions)";
        ui_draw_text(&cv, prov_txt, (RECT){ ly.rc_provider.left + dpi_scale(12, dpi), ly.rc_provider.top, ly.rc_provider.right - dpi_scale(32, dpi), ly.rc_provider.bottom },
                     g_f_body, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ui_draw_chevron(&cv, ly.rc_provider.right - dpi_scale(16, dpi), (ly.rc_provider.top + ly.rc_provider.bottom) / 2,
                        (float)dpi_scale(4, dpi), provider_open, provider_open ? UI_COL_PRIMARY : UI_COL_TEXT_MUTED);

        ui_draw_text(&cv, L"API Base URL", (RECT){ lx, ly.rc_base_url.top - dpi_scale(22, dpi), rx, ly.rc_base_url.top - dpi_scale(4, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_input_shell(&cv, ly.rc_base_url, dpi, g_focused_edit == GetDlgItem(hwnd, IDC_EDT_BASE_URL),
                         g_hover_hit == HIT_INPUT_BASE_URL, false);

        ui_draw_text(&cv, L"API Key", (RECT){ lx, ly.rc_api_key.top - dpi_scale(22, dpi), rx, ly.rc_api_key.top - dpi_scale(4, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_input_shell(&cv, ly.rc_api_key, dpi, g_focused_edit == GetDlgItem(hwnd, IDC_EDT_API_KEY),
                         g_hover_hit == HIT_INPUT_API_KEY || g_hover_hit == HIT_BTN_SHOW_KEY, false);
        ui_fill_rrect(&cv, ly.rc_show_key, (float)dpi_scale(6, dpi),
                      (g_hover_hit == HIT_BTN_SHOW_KEY) ? UI_COL_PRIMARY_SOFT : UI_COL_CANVAS, 255);
        ui_draw_text(&cv, g_show_key ? L"隐藏" : L"显示", ly.rc_show_key, g_f_small,
                     (g_hover_hit == HIT_BTN_SHOW_KEY) ? UI_COL_PRIMARY : UI_COL_TEXT_SEC,
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        ui_draw_text(&cv, L"模型名称", (RECT){ lx, ly.rc_model.top - dpi_scale(22, dpi), rx, ly.rc_model.top - dpi_scale(4, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        bool model_open = g_dropdown == DROPDOWN_MODELS;
        draw_input_shell(&cv, ly.rc_model, dpi, model_open || g_focused_edit == GetDlgItem(hwnd, IDC_EDT_MODEL),
                         g_hover_hit == HIT_INPUT_MODEL || g_hover_hit == HIT_DROPDOWN_MODEL, false);
        ui_draw_chevron(&cv, (ly.rc_model_arrow.left + ly.rc_model_arrow.right) / 2,
                        (ly.rc_model_arrow.top + ly.rc_model_arrow.bottom) / 2,
                        (float)dpi_scale(4, dpi), model_open,
                        model_open ? UI_COL_PRIMARY : (g_models.count ? UI_COL_TEXT_SEC : UI_COL_TEXT_MUTED));
        draw_soft_button(&cv, ly.rc_fetch_models, dpi, g_fetching_models ? L"获取中…" : L"获取模型",
                         false, g_hover_hit == HIT_BTN_FETCH_MODELS, g_fetching_models);
        draw_soft_button(&cv, ly.rc_test_btn, dpi, g_testing_api ? L"测试中..." : L"测试接口连接",
                         false, g_hover_hit == HIT_BTN_TEST_API, g_testing_api);
    } else if (g_active_tab == 1) {
        ui_shadow_rrect(&cv, ly.rc_card_rewrite, card_rad, (float)dpi_scale(6, dpi), dpi_scale(2, dpi), RGB(15, 23, 42), 14);
        ui_fill_rrect(&cv, ly.rc_card_rewrite, card_rad, UI_COL_CARD, 255);
        ui_stroke_rrect(&cv, ly.rc_card_rewrite, card_rad, 1.0f, UI_COL_CARD_BORDER, 255);

        int lx = ly.rc_card_rewrite.left + pad;
        int inset = dpi_scale(12, dpi);
        ui_draw_text(&cv, L"英文转写",
                     (RECT){ lx, ly.rc_sw_triple.top, ly.rc_sw_triple.left - inset, ly.rc_sw_triple.bottom },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ui_draw_switch(&cv, ly.rc_sw_triple, g_draft_cfg.triple_space_enabled, g_hover_hit == HIT_SW_TRIPLE_SPACE, false);

        ui_shadow_rrect(&cv, ly.rc_card_selection, card_rad, (float)dpi_scale(6, dpi), dpi_scale(2, dpi), RGB(15, 23, 42), 14);
        ui_fill_rrect(&cv, ly.rc_card_selection, card_rad, UI_COL_CARD, 255);
        ui_stroke_rrect(&cv, ly.rc_card_selection, card_rad, 1.0f, UI_COL_CARD_BORDER, 255);
        int selection_top = ly.rc_card_selection.top;
        int label_right = ly.rc_sw_sel.left - inset;
        ui_draw_text(&cv, L"划词翻译",
                     (RECT){ lx, selection_top + dpi_scale(16, dpi), label_right, selection_top + dpi_scale(36, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        bool selection_enabled = g_draft_cfg.selection_translate_enabled;
        bool auto_translate = g_draft_cfg.selection_auto_translate;
        const wchar_t *selection_hint = auto_translate ? L"选中文字后松开鼠标即可翻译"
                                                       : L"选中文字后长按空格 1.3 秒";
        ui_draw_text(&cv, selection_hint,
                     (RECT){ lx, selection_top + dpi_scale(40, dpi), label_right, selection_top + dpi_scale(60, dpi) },
                     g_f_small, selection_enabled ? UI_COL_TEXT_SEC : UI_COL_TEXT_MUTED,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ui_draw_switch(&cv, ly.rc_sw_sel, selection_enabled, g_hover_hit == HIT_SW_SELECTION, false);

        int auto_divider = ly.rc_sw_auto.top - dpi_scale(16, dpi);
        ui_fill_rect(&cv, (RECT){ lx, auto_divider, ly.rc_card_selection.right - pad, auto_divider + 1 },
                     UI_COL_DIVIDER, 255);
        ui_draw_text(&cv, L"划词后自动翻译",
                     (RECT){ lx + inset, ly.rc_sw_auto.top, label_right, ly.rc_sw_auto.bottom },
                     g_f_body, selection_enabled ? UI_COL_TEXT_SEC : UI_COL_TEXT_MUTED,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ui_draw_switch(&cv, ly.rc_sw_auto, auto_translate, g_hover_hit == HIT_SW_AUTO_TRANS, !selection_enabled);

        ui_draw_text(&cv, L"转写连击间隔",
                     (RECT){ lx, ly.rc_timeout.top, ly.rc_step_minus.left - inset, ly.rc_timeout.bottom },
                     g_f_body, UI_COL_TEXT_SEC, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_soft_button(&cv, ly.rc_step_minus, dpi, L"-", false, g_hover_hit == HIT_BTN_STEP_MINUS, false);
        draw_input_shell(&cv, ly.rc_timeout, dpi, g_focused_edit == GetDlgItem(hwnd, IDC_EDT_TIMEOUT_MS),
                         g_hover_hit == HIT_INPUT_TIMEOUT, false);
        ui_draw_text(&cv, L"ms", ly.rc_timeout_unit, g_f_body, UI_COL_TEXT_SEC, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        draw_soft_button(&cv, ly.rc_step_plus, dpi, L"+", false, g_hover_hit == HIT_BTN_STEP_PLUS, false);

        ui_shadow_rrect(&cv, ly.rc_card_startup, card_rad, (float)dpi_scale(6, dpi), dpi_scale(2, dpi), RGB(15, 23, 42), 14);
        ui_fill_rrect(&cv, ly.rc_card_startup, card_rad, UI_COL_CARD, 255);
        ui_stroke_rrect(&cv, ly.rc_card_startup, card_rad, 1.0f, UI_COL_CARD_BORDER, 255);
        ui_draw_text(&cv, L"开机自启",
                     (RECT){ lx, ly.rc_sw_startup.top, ly.rc_sw_startup.left - inset, ly.rc_sw_startup.bottom },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        ui_draw_switch(&cv, ly.rc_sw_startup, g_draft_startup_enabled, g_hover_hit == HIT_SW_STARTUP, false);
    } else {
        ui_shadow_rrect(&cv, ly.rc_card2_a, card_rad, (float)dpi_scale(6, dpi), dpi_scale(2, dpi), RGB(15, 23, 42), 14);
        ui_fill_rrect(&cv, ly.rc_card2_a, card_rad, UI_COL_CARD, 255);
        ui_stroke_rrect(&cv, ly.rc_card2_a, card_rad, 1.0f, UI_COL_CARD_BORDER, 255);
        ui_draw_text(&cv, L"英文转写",
                     (RECT){ ly.rc_card2_a.left + pad, ly.rc_card2_a.top + dpi_scale(14, dpi), ly.rc_card2_a.right - pad, ly.rc_card2_a.top + dpi_scale(40, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_input_shell(&cv, ly.rc_rewrite_box, dpi, g_focused_edit == GetDlgItem(hwnd, IDC_EDT_REWRITE_PROMPT),
                         g_hover_hit == HIT_INPUT_REWRITE_PROMPT, false);

        ui_shadow_rrect(&cv, ly.rc_card2_b, card_rad, (float)dpi_scale(6, dpi), dpi_scale(2, dpi), RGB(15, 23, 42), 14);
        ui_fill_rrect(&cv, ly.rc_card2_b, card_rad, UI_COL_CARD, 255);
        ui_stroke_rrect(&cv, ly.rc_card2_b, card_rad, 1.0f, UI_COL_CARD_BORDER, 255);
        ui_draw_text(&cv, L"划词翻译",
                     (RECT){ ly.rc_card2_b.left + pad, ly.rc_card2_b.top + dpi_scale(14, dpi), ly.rc_card2_b.right - pad, ly.rc_card2_b.top + dpi_scale(40, dpi) },
                     g_f_bold, UI_COL_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_input_shell(&cv, ly.rc_translate_box, dpi, g_focused_edit == GetDlgItem(hwnd, IDC_EDT_TRANSLATE_PROMPT),
                         g_hover_hit == HIT_INPUT_TRANSLATE_PROMPT, false);
    }

    /* Footer Status & Action Buttons */
    if (g_status_text[0]) {
        COLORREF st_fg = UI_COL_TEXT_SEC;
        if (g_status_kind == 1) st_fg = UI_COL_SUCCESS_FG;
        else if (g_status_kind == 2) st_fg = UI_COL_DANGER_FG;
        ui_draw_text(&cv, g_status_text, ly.rc_status, g_f_small, st_fg,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    draw_soft_button(&cv, ly.rc_btn_close, dpi, L"关闭", false, g_hover_hit == HIT_BTN_CLOSE, false);
    draw_soft_button(&cv, ly.rc_btn_save, dpi, L"保存设置", true, g_hover_hit == HIT_BTN_SAVE, false);

    RECT area = cv.clip;
    BitBlt(hdc_out, area.left, area.top, area.right - area.left, area.bottom - area.top,
           cv.hdc, area.left, area.top, SRCCOPY);
}

static HitId hit_test_settings(const SettingsLayout *ly, POINT pt) {
    if (PtInRect(&ly->rc_min, pt)) return HIT_MINIMIZE;
    if (PtInRect(&ly->rc_close, pt)) return HIT_CLOSE;
    for (int i = 0; i < 3; i++) {
        if (PtInRect(&ly->rc_tab[i], pt)) return (HitId)(HIT_TAB_0 + i);
    }
    if (PtInRect(&ly->rc_btn_close, pt)) return HIT_BTN_CLOSE;
    if (PtInRect(&ly->rc_btn_save, pt)) return HIT_BTN_SAVE;

    if (g_active_tab == 0) {
        if (PtInRect(&ly->rc_provider, pt)) return HIT_DROPDOWN_PROVIDER;
        if (PtInRect(&ly->rc_show_key, pt)) return HIT_BTN_SHOW_KEY;
        if (PtInRect(&ly->rc_base_url, pt)) return HIT_INPUT_BASE_URL;
        if (PtInRect(&ly->rc_api_key, pt)) return HIT_INPUT_API_KEY;
        if (g_models.count && PtInRect(&ly->rc_model_arrow, pt)) return HIT_DROPDOWN_MODEL;
        if (PtInRect(&ly->rc_model, pt)) return HIT_INPUT_MODEL;
        if (PtInRect(&ly->rc_fetch_models, pt)) return HIT_BTN_FETCH_MODELS;
        if (PtInRect(&ly->rc_test_btn, pt)) return HIT_BTN_TEST_API;
    } else if (g_active_tab == 1) {
        if (PtInRect(&ly->rc_sw_triple, pt)) return HIT_SW_TRIPLE_SPACE;
        if (PtInRect(&ly->rc_step_minus, pt)) return HIT_BTN_STEP_MINUS;
        if (PtInRect(&ly->rc_timeout, pt)) return HIT_INPUT_TIMEOUT;
        if (PtInRect(&ly->rc_step_plus, pt)) return HIT_BTN_STEP_PLUS;
        if (PtInRect(&ly->rc_sw_sel, pt)) return HIT_SW_SELECTION;
        if (g_draft_cfg.selection_translate_enabled && PtInRect(&ly->rc_sw_auto, pt)) return HIT_SW_AUTO_TRANS;
        if (PtInRect(&ly->rc_card_startup, pt)) return HIT_SW_STARTUP;
    } else {
        if (PtInRect(&ly->rc_reset_prompts, pt)) return HIT_BTN_RESET_PROMPTS;
        if (PtInRect(&ly->rc_rewrite_box, pt)) return HIT_INPUT_REWRITE_PROMPT;
        if (PtInRect(&ly->rc_translate_box, pt)) return HIT_INPUT_TRANSLATE_PROMPT;
    }
    return HIT_NONE;
}

static void invalidate_hit(HWND hwnd, const SettingsLayout *ly, HitId hit) {
    const RECT *bounds;
    switch (hit) {
        case HIT_MINIMIZE: bounds = &ly->rc_min; break;
        case HIT_CLOSE: bounds = &ly->rc_close; break;
        case HIT_TAB_0:
        case HIT_TAB_1:
        case HIT_TAB_2: bounds = &ly->rc_tab[hit - HIT_TAB_0]; break;
        case HIT_DROPDOWN_PROVIDER: bounds = &ly->rc_provider; break;
        case HIT_INPUT_BASE_URL: bounds = &ly->rc_base_url; break;
        case HIT_BTN_SHOW_KEY:
        case HIT_INPUT_API_KEY: bounds = &ly->rc_api_key; break;
        case HIT_DROPDOWN_MODEL:
        case HIT_INPUT_MODEL: bounds = &ly->rc_model; break;
        case HIT_BTN_FETCH_MODELS: bounds = &ly->rc_fetch_models; break;
        case HIT_BTN_TEST_API: bounds = &ly->rc_test_btn; break;
        case HIT_SW_TRIPLE_SPACE: bounds = &ly->rc_sw_triple; break;
        case HIT_BTN_STEP_MINUS: bounds = &ly->rc_step_minus; break;
        case HIT_INPUT_TIMEOUT: bounds = &ly->rc_timeout; break;
        case HIT_BTN_STEP_PLUS: bounds = &ly->rc_step_plus; break;
        case HIT_SW_SELECTION: bounds = &ly->rc_sw_sel; break;
        case HIT_SW_AUTO_TRANS: bounds = &ly->rc_sw_auto; break;
        case HIT_SW_STARTUP: bounds = &ly->rc_sw_startup; break;
        case HIT_BTN_RESET_PROMPTS: bounds = &ly->rc_reset_prompts; break;
        case HIT_INPUT_REWRITE_PROMPT: bounds = &ly->rc_rewrite_box; break;
        case HIT_INPUT_TRANSLATE_PROMPT: bounds = &ly->rc_translate_box; break;
        case HIT_BTN_CLOSE: bounds = &ly->rc_btn_close; break;
        case HIT_BTN_SAVE: bounds = &ly->rc_btn_save; break;
        default: return;
    }
    RECT dirty = *bounds;
    int padding = dpi_scale(6, ly->dpi);
    InflateRect(&dirty, padding, padding);
    InvalidateRect(hwnd, &dirty, FALSE);
}

static void invalidate_edit_focus(HWND hwnd, HWND edit) {
    static const HitId hits[] = {
        HIT_INPUT_BASE_URL, HIT_INPUT_API_KEY, HIT_INPUT_MODEL, HIT_INPUT_TIMEOUT,
        HIT_INPUT_REWRITE_PROMPT, HIT_INPUT_TRANSLATE_PROMPT
    };
    int index = GetDlgCtrlID(edit) - IDC_EDT_BASE_URL;
    if (index < 0 || index >= (int)ARRAYSIZE(hits)) return;
    SettingsLayout layout;
    compute_layout(hwnd, &layout);
    invalidate_hit(hwnd, &layout, hits[index]);
}

static void switch_tab(HWND hwnd, int new_tab) {
    if (new_tab < 0 || new_tab > 2 || new_tab == g_active_tab) return;
    dropdown_close();
    sync_visible_edits_to_draft(hwnd);
    g_active_tab = new_tab;
    g_focused_edit = NULL;
    SetFocus(hwnd);
    sync_draft_to_all_edits(hwnd);
    layout_child_edits(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

static unsigned __stdcall test_api_thread(void *arg) {
    TestApiJobArg *job = (TestApiJobArg *)arg;
    if (!job) return 0;
    LONG seq = job->seq;
    ULONGLONG t0 = GetTickCount64();
    char *out_text = NULL;
    char *out_err = NULL;
    bool ok = llm_request_sync(&job->cfg, "Reply with the single word OK.", "OK", true, &out_text, &out_err);
    DWORD elapsed = (DWORD)(GetTickCount64() - t0);
    free(job);

    if (seq != InterlockedCompareExchange(&g_test_api_seq, 0, 0)) {
        free(out_text);
        free(out_err);
        return 0;
    }

    TestApiResultMsg *res = (TestApiResultMsg *)calloc(1, sizeof(TestApiResultMsg));
    if (res) {
        res->seq = seq;
        res->ok = ok;
        res->elapsed_ms = elapsed;
        if (ok) {
            size_t cap = strlen(out_text ? out_text : "") + 96;
            res->message_utf8 = (char *)malloc(cap);
            if (res->message_utf8) {
                snprintf(res->message_utf8, cap, "✓ 连接成功 (%lu ms): %s",
                         (unsigned long)elapsed, out_text ? out_text : "OK");
            }
        } else {
            size_t cap = strlen(out_err ? out_err : "") + 96;
            res->message_utf8 = (char *)malloc(cap);
            if (res->message_utf8) {
                snprintf(res->message_utf8, cap, "✗ 连接失败 (%lu ms): %s",
                         (unsigned long)elapsed, out_err ? out_err : "未知错误");
            }
        }
        if (!PostMessageW(g_hwnd_main, WM_APP_TEST_API_DONE, 0, (LPARAM)res)) {
            free(res->message_utf8);
            free(res);
        }
    }
    free(out_text);
    free(out_err);
    return 0;
}

static unsigned __stdcall fetch_models_thread(void *arg) {
    ModelFetchJob *job = arg;
    if (!llm_list_models(&job->cfg, &job->models, &job->error) && !job->error) {
        job->error = gt_strdup("获取模型失败");
    }
    SecureZeroMemory(job->cfg.api_key, sizeof(job->cfg.api_key));
    if (!PostMessageW(g_hwnd_main, WM_APP_MODELS_DONE, 0, (LPARAM)job)) {
        llm_model_list_free(&job->models);
        free(job->error);
        free(job);
    }
    return 0;
}

static void handle_click_action(HWND hwnd, HitId hit) {
    if (hit != HIT_DROPDOWN_PROVIDER && hit != HIT_DROPDOWN_MODEL) dropdown_close();

    switch (hit) {
        case HIT_MINIMIZE:
            ShowWindow(hwnd, SW_MINIMIZE);
            break;

        case HIT_CLOSE:
        case HIT_BTN_CLOSE:
            DestroyWindow(hwnd);
            break;

        case HIT_TAB_0: switch_tab(hwnd, 0); break;
        case HIT_TAB_1: switch_tab(hwnd, 1); break;
        case HIT_TAB_2: switch_tab(hwnd, 2); break;

        case HIT_DROPDOWN_PROVIDER:
            if (g_dropdown == DROPDOWN_PROVIDER) dropdown_close(); else dropdown_open(DROPDOWN_PROVIDER);
            break;

        case HIT_DROPDOWN_MODEL:
            if (g_dropdown == DROPDOWN_MODELS) dropdown_close(); else dropdown_open(DROPDOWN_MODELS);
            break;

        case HIT_BTN_FETCH_MODELS: {
            if (g_fetching_models) break;
            sync_visible_edits_to_draft(hwnd);
            ModelFetchJob *job = calloc(1, sizeof(*job));
            if (!job) {
                set_status(2, L"内存不足，可手动填写模型");
                break;
            }
            job->cfg = g_draft_cfg;
            job->revision = g_models_revision;
            uintptr_t thread = _beginthreadex(NULL, 0, fetch_models_thread, job, 0, NULL);
            if (!thread) {
                free(job);
                set_status(2, L"无法启动模型获取，可手动填写模型");
                break;
            }
            CloseHandle((HANDLE)thread);
            g_fetching_models = true;
            set_status(0, L"");
            break;
        }

        case HIT_INPUT_BASE_URL:
            SetFocus(GetDlgItem(hwnd, IDC_EDT_BASE_URL));
            break;
        case HIT_INPUT_API_KEY:
            SetFocus(GetDlgItem(hwnd, IDC_EDT_API_KEY));
            break;
        case HIT_INPUT_MODEL:
            SetFocus(GetDlgItem(hwnd, IDC_EDT_MODEL));
            break;
        case HIT_INPUT_TIMEOUT:
            SetFocus(GetDlgItem(hwnd, IDC_EDT_TIMEOUT_MS));
            break;
        case HIT_INPUT_REWRITE_PROMPT:
            SetFocus(GetDlgItem(hwnd, IDC_EDT_REWRITE_PROMPT));
            break;
        case HIT_INPUT_TRANSLATE_PROMPT:
            SetFocus(GetDlgItem(hwnd, IDC_EDT_TRANSLATE_PROMPT));
            break;

        case HIT_BTN_SHOW_KEY: {
            g_show_key = !g_show_key;
            HWND edt = GetDlgItem(hwnd, IDC_EDT_API_KEY);
            SendMessageW(edt, EM_SETPASSWORDCHAR, g_show_key ? 0 : (WPARAM)L'●', 0);
            InvalidateRect(edt, NULL, TRUE);
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        }

        case HIT_BTN_TEST_API: {
            if (g_testing_api) break;
            sync_visible_edits_to_draft(hwnd);
            TestApiJobArg *job = (TestApiJobArg *)malloc(sizeof(TestApiJobArg));
            if (!job) break;
            job->cfg = g_draft_cfg;
            job->seq = InterlockedIncrement(&g_test_api_seq);
            g_testing_api = true;
            set_status(3, L"正在发送测试请求，请稍候...");
            uintptr_t th = _beginthreadex(NULL, 0, test_api_thread, job, 0, NULL);
            if (th) {
                CloseHandle((HANDLE)th);
            } else {
                free(job);
                g_testing_api = false;
                set_status(2, L"✗ 创建测试线程失败");
            }
            break;
        }

        case HIT_SW_TRIPLE_SPACE:
            g_draft_cfg.triple_space_enabled = !g_draft_cfg.triple_space_enabled;
            InvalidateRect(hwnd, NULL, FALSE);
            break;

        case HIT_BTN_STEP_MINUS:
        case HIT_BTN_STEP_PLUS: {
            sync_visible_edits_to_draft(hwnd);
            int delta = (hit == HIT_BTN_STEP_PLUS) ? 25 : -25;
            int t = g_draft_cfg.triple_space_timeout_ms + delta;
            if (t < 120) t = 120;
            if (t > 450) t = 450;
            g_draft_cfg.triple_space_timeout_ms = t;
            char tbuf[32];
            snprintf(tbuf, sizeof(tbuf), "%d", t);
            write_edit_utf8(hwnd, IDC_EDT_TIMEOUT_MS, tbuf, false);
            break;
        }

        case HIT_SW_SELECTION:
            g_draft_cfg.selection_translate_enabled = !g_draft_cfg.selection_translate_enabled;
            InvalidateRect(hwnd, NULL, FALSE);
            break;

        case HIT_SW_AUTO_TRANS:
            g_draft_cfg.selection_auto_translate = !g_draft_cfg.selection_auto_translate;
            InvalidateRect(hwnd, NULL, FALSE);
            break;

        case HIT_SW_STARTUP:
            g_draft_startup_enabled = !g_draft_startup_enabled;
            InvalidateRect(hwnd, NULL, FALSE);
            break;

        case HIT_BTN_RESET_PROMPTS: {
            AppConfig def_cfg;
            config_set_defaults(&def_cfg);
            safe_strcpy(g_draft_cfg.rewrite_prompt, sizeof(g_draft_cfg.rewrite_prompt), def_cfg.rewrite_prompt);
            safe_strcpy(g_draft_cfg.translate_prompt, sizeof(g_draft_cfg.translate_prompt), def_cfg.translate_prompt);
            write_edit_utf8(hwnd, IDC_EDT_REWRITE_PROMPT, g_draft_cfg.rewrite_prompt, true);
            write_edit_utf8(hwnd, IDC_EDT_TRANSLATE_PROMPT, g_draft_cfg.translate_prompt, true);
            set_status(3, L"已恢复两组默认提示词，保存后生效");
            break;
        }

        case HIT_BTN_SAVE:
            sync_visible_edits_to_draft(hwnd);
            if (config_update_and_save(&g_draft_cfg)) {
                if (g_on_changed) g_on_changed();
                if (g_draft_startup_enabled != config_startup_enabled() &&
                    !config_set_startup_enabled(g_draft_startup_enabled)) {
                    set_status(2, L"其他设置已保存，开机自启设置失败。");
                } else {
                    set_status(1, L"✓ 设置已保存并立即生效");
                }
            } else {
                set_status(2, L"✗ 保存 config.json 失败，请检查目录写入权限");
            }
            break;

        default:
            break;
    }
}

static LRESULT CALLBACK settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            UINT dpi = get_dpi_for_hwnd(hwnd);
            init_resources(dpi);
            refresh_window_icons(hwnd, dpi);

            config_get_snapshot(&g_draft_cfg);
            g_draft_startup_enabled = config_startup_enabled();
            InterlockedIncrement(&g_test_api_seq);
            g_active_tab = 0;
            g_show_key = false;
            g_testing_api = false;
            g_dropdown = DROPDOWN_NONE;
            g_hover_hit = HIT_NONE;
            g_down_hit = HIT_NONE;
            g_focused_edit = NULL;
            set_status(0, L"");

            HWND e;
            e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
                                0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_EDT_BASE_URL, g_hinst, NULL);
            SendMessageW(e, WM_SETFONT, (WPARAM)g_f_body, FALSE);

            e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
                                0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_EDT_API_KEY, g_hinst, NULL);
            SendMessageW(e, WM_SETFONT, (WPARAM)g_f_body, FALSE);
            SendMessageW(e, EM_SETPASSWORDCHAR, (WPARAM)L'●', 0);

            e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL,
                                0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_EDT_MODEL, g_hinst, NULL);
            SendMessageW(e, WM_SETFONT, (WPARAM)g_f_body, FALSE);

            e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_NUMBER | ES_CENTER,
                                0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_EDT_TIMEOUT_MS, g_hinst, NULL);
            SendMessageW(e, WM_SETFONT, (WPARAM)g_f_body, FALSE);

            e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                                0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_EDT_REWRITE_PROMPT, g_hinst, NULL);
            SendMessageW(e, WM_SETFONT, (WPARAM)g_f_body, FALSE);

            e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                                0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_EDT_TRANSLATE_PROMPT, g_hinst, NULL);
            SendMessageW(e, WM_SETFONT, (WPARAM)g_f_body, FALSE);

            sync_draft_to_all_edits(hwnd);
            layout_child_edits(hwnd);
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_NCHITTEST: {
            LRESULT hit = DefWindowProcW(hwnd, msg, wParam, lParam);
            if (hit == HTCLIENT) {
                POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
                ScreenToClient(hwnd, &pt);
                SettingsLayout ly;
                compute_layout(hwnd, &ly);
                if (pt.y < ly.header_h) {
                    HitId hit_id = hit_test_settings(&ly, pt);
                    if (hit_id == HIT_NONE) return HTCAPTION;
                }
            }
            return hit;
        }

        case WM_MOVE:
            dropdown_close();
            return 0;

        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED) {
                layout_child_edits(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;

        case WM_DPICHANGED: {
            UINT new_dpi = HIWORD(wParam);
            const RECT *sug = (const RECT *)lParam;
            dropdown_close();
            refresh_fonts(new_dpi);
            refresh_window_icons(hwnd, new_dpi);
            static const int kEditIds[] = {
                IDC_EDT_BASE_URL, IDC_EDT_API_KEY, IDC_EDT_MODEL,
                IDC_EDT_TIMEOUT_MS, IDC_EDT_REWRITE_PROMPT, IDC_EDT_TRANSLATE_PROMPT
            };
            for (size_t i = 0; i < sizeof(kEditIds) / sizeof(kEditIds[0]); i++) {
                HWND ctrl = GetDlgItem(hwnd, kEditIds[i]);
                if (ctrl) SendMessageW(ctrl, WM_SETFONT, (WPARAM)g_f_body, TRUE);
            }
            if (sug) {
                SetWindowPos(hwnd, NULL, sug->left, sug->top,
                             sug->right - sug->left, sug->bottom - sug->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            layout_child_edits(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                dropdown_close();
            }
            return 0;

        case WM_MOUSEMOVE: {
            if (!g_tracking_mouse) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                g_tracking_mouse = true;
            }
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            SettingsLayout ly;
            compute_layout(hwnd, &ly);
            HitId hit = hit_test_settings(&ly, pt);
            if (hit != g_hover_hit) {
                invalidate_hit(hwnd, &ly, g_hover_hit);
                invalidate_hit(hwnd, &ly, hit);
                g_hover_hit = hit;
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            g_tracking_mouse = false;
            if (g_hover_hit != HIT_NONE) {
                SettingsLayout layout;
                compute_layout(hwnd, &layout);
                invalidate_hit(hwnd, &layout, g_hover_hit);
                g_hover_hit = HIT_NONE;
            }
            return 0;

        case WM_LBUTTONDOWN: {
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            SettingsLayout ly;
            compute_layout(hwnd, &ly);
            g_down_hit = hit_test_settings(&ly, pt);
            if (g_down_hit != HIT_DROPDOWN_PROVIDER && g_down_hit != HIT_DROPDOWN_MODEL) {
                dropdown_close();
            }
            if (g_down_hit == HIT_NONE) {
                SetFocus(hwnd);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
            SettingsLayout ly;
            compute_layout(hwnd, &ly);
            HitId hit = hit_test_settings(&ly, pt);
            HitId down = g_down_hit;
            g_down_hit = HIT_NONE;
            if (hit != HIT_NONE && hit == down) {
                handle_click_action(hwnd, hit);
            }
            return 0;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdcEdit = (HDC)wParam;
            HWND hEdit = (HWND)lParam;
            SetTextColor(hdcEdit, UI_COL_TEXT);
            if (hEdit == g_focused_edit) {
                SetBkColor(hdcEdit, UI_COL_CARD);
                return (LRESULT)g_br_focus;
            }
            SetBkColor(hdcEdit, UI_COL_INPUT_BG);
            return (LRESULT)g_br_idle;
        }

        case WM_MOUSEWHEEL:
            if (g_dropdown == DROPDOWN_MODELS) {
                RECT box;
                POINT point = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
                if (GetWindowRect(g_hwnd_dropdown, &box) && PtInRect(&box, point)) {
                    scroll_models(GET_WHEEL_DELTA_WPARAM(wParam));
                    return 0;
                }
            }
            break;

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (code == EN_CHANGE && (id == IDC_EDT_BASE_URL || id == IDC_EDT_API_KEY)) {
                char value[sizeof(g_draft_cfg.api_base_url)];
                char *current = id == IDC_EDT_BASE_URL ? g_draft_cfg.api_base_url : g_draft_cfg.api_key;
                size_t capacity = id == IDC_EDT_BASE_URL ? sizeof(g_draft_cfg.api_base_url) : sizeof(g_draft_cfg.api_key);
                if (read_edit_utf8(hwnd, id, value, sizeof(value)) && strcmp(value, current) != 0) {
                    safe_strcpy(current, capacity, value);
                    forget_models();
                }
                return 0;
            }
            if (code == EN_CHANGE && id == IDC_EDT_MODEL && g_dropdown == DROPDOWN_MODELS) {
                dropdown_close();
                return 0;
            }
            if (code == EN_SETFOCUS) {
                dropdown_close();
                g_focused_edit = (HWND)lParam;
                invalidate_edit_focus(hwnd, g_focused_edit);
                return 0;
            }
            if (code == EN_KILLFOCUS) {
                if (g_focused_edit == (HWND)lParam) {
                    invalidate_edit_focus(hwnd, g_focused_edit);
                    g_focused_edit = NULL;
                }
                return 0;
            }
            if (id == IDCANCEL) {
                if (g_dropdown != DROPDOWN_NONE) {
                    dropdown_close();
                } else {
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            break;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_settings(hwnd, hdc, &ps.rcPaint);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            dropdown_close();
            forget_models();
            InterlockedIncrement(&g_test_api_seq);
            g_testing_api = false;
            g_hwnd_settings = NULL;
            g_focused_edit = NULL;
            destroy_resources();
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ui_settings_init(HINSTANCE hInst, HWND hwndMain, SettingsChangedCallback on_changed) {
    g_hinst = hInst;
    g_hwnd_main = hwndMain;
    g_on_changed = on_changed;

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = settings_wnd_proc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = SETTINGS_CLASS_W;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = dropdown_wnd_proc;
    wc.lpszClassName = DROPDOWN_CLASS_W;
    RegisterClassExW(&wc);

    g_hwnd_dropdown = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        DROPDOWN_CLASS_W, L"", WS_POPUP,
        0, 0, 200, 100, NULL, NULL, hInst, NULL);
}

void ui_settings_show(void) {
    if (g_hwnd_settings && IsWindow(g_hwnd_settings)) {
        if (IsIconic(g_hwnd_settings)) ShowWindow(g_hwnd_settings, SW_RESTORE);
        SetForegroundWindow(g_hwnd_settings);
        return;
    }

    POINT pt;
    GetCursorPos(&pt);
    UINT dpi = get_dpi_for_point(pt);
    int win_w = dpi_scale(700, dpi);
    int win_h = dpi_scale(520, dpi);

    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    RECT work = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    if (hMon && GetMonitorInfoW(hMon, &mi)) work = mi.rcWork;
    int x = work.left + ((work.right - work.left) - win_w) / 2;
    int y = work.top + ((work.bottom - work.top) - win_h) / 2;

    g_hwnd_settings = CreateWindowExW(
        WS_EX_APPWINDOW, SETTINGS_CLASS_W, GT_APP_NAME_W,
        WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN,
        x, y, win_w, win_h, NULL, NULL, g_hinst, NULL);
    if (g_hwnd_settings) {
        DWORD pref = 2; /* DWMWCP_ROUND */
        DwmSetWindowAttribute(g_hwnd_settings, 33, &pref, sizeof(pref));
        BOOL dark = FALSE;
        DwmSetWindowAttribute(g_hwnd_settings, 20, &dark, sizeof(dark));
        COLORREF border_col = UI_COL_CARD_BORDER;
        DwmSetWindowAttribute(g_hwnd_settings, 34 /* DWMWA_BORDER_COLOR */, &border_col, sizeof(border_col));

        ShowWindow(g_hwnd_settings, SW_SHOW);
        UpdateWindow(g_hwnd_settings);
        SetForegroundWindow(g_hwnd_settings);
    }
}

HWND ui_settings_get_hwnd(void) {
    return g_hwnd_settings;
}

bool ui_settings_is_own_window(HWND hwnd) {
    if (!hwnd) return false;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    return (hwnd == g_hwnd_settings || root == g_hwnd_settings ||
            hwnd == g_hwnd_dropdown || root == g_hwnd_dropdown);
}

bool ui_settings_handle_key(const MSG *msg) {
    if (!ui_settings_is_own_window(msg->hwnd)) return false;
    if (msg->wParam == VK_ESCAPE && g_dropdown != DROPDOWN_NONE) {
        dropdown_close();
        return true;
    }
    if (g_dropdown == DROPDOWN_NONE) {
        if (g_active_tab == 0 && g_models.count && msg->hwnd == GetDlgItem(g_hwnd_settings, IDC_EDT_MODEL) &&
            (msg->wParam == VK_DOWN || msg->wParam == VK_F4)) {
            dropdown_open(DROPDOWN_MODELS);
            return true;
        }
        return false;
    }
    int next = g_dropdown_hover;
    int rows = g_dropdown_layout.visible_rows;
    switch (msg->wParam) {
        case VK_DOWN: next = next < 0 ? g_dropdown_first : next + 1; break;
        case VK_UP: next = next < 0 ? g_dropdown_first : next - 1; break;
        case VK_NEXT: next = next < 0 ? g_dropdown_first : next + rows; break;
        case VK_PRIOR: next = next < 0 ? g_dropdown_first : next - rows; break;
        case VK_RETURN: dropdown_select(next < 0 ? g_dropdown_first : next); return true;
        default: return false;
    }
    if (next < 0) next = 0;
    if (next >= dropdown_count()) next = dropdown_count() - 1;
    if (next < g_dropdown_first) g_dropdown_first = next;
    if (next >= g_dropdown_first + rows) g_dropdown_first = next - rows + 1;
    g_dropdown_hover = next;
    render_dropdown_layered();
    return true;
}

void ui_settings_sync_external_toggles(void) {
    if (!g_hwnd_settings || !IsWindow(g_hwnd_settings)) return;
    AppConfig snap;
    config_get_snapshot(&snap);
    g_draft_cfg.triple_space_enabled = snap.triple_space_enabled;
    g_draft_cfg.selection_translate_enabled = snap.selection_translate_enabled;
    g_draft_cfg.selection_auto_translate = snap.selection_auto_translate;
    InvalidateRect(g_hwnd_settings, NULL, FALSE);
}

void ui_settings_on_test_done(const TestApiResultMsg *res) {
    if (!res || res->seq != InterlockedCompareExchange(&g_test_api_seq, 0, 0)) {
        return;
    }
    g_testing_api = false;
    if (!g_hwnd_settings || !IsWindow(g_hwnd_settings)) return;
    if (res->message_utf8) {
        wchar_t *w = utf8_to_wide_alloc(res->message_utf8);
        if (w) {
            set_status(res->ok ? 1 : 2, w);
            free(w);
            return;
        }
    }
    InvalidateRect(g_hwnd_settings, NULL, FALSE);
}

void ui_settings_on_models_done(LPARAM result) {
    ModelFetchJob *job = (ModelFetchJob *)result;
    g_fetching_models = false;
    if (g_hwnd_settings && job->revision == g_models_revision) {
        if (job->error) {
            wchar_t *error = utf8_to_wide_alloc(job->error);
            set_status(2, error ? error : L"获取模型失败，可手动填写");
            free(error);
        } else if (!job->models.count) {
            set_status(3, L"没有可选模型，可手动填写");
        } else {
            if (g_dropdown == DROPDOWN_MODELS) dropdown_close();
            llm_model_list_free(&g_models);
            g_models = job->models;
            job->models = (LlmModelList){0};
            if (g_active_tab == 0 && GetForegroundWindow() == g_hwnd_settings) dropdown_open(DROPDOWN_MODELS);
        }
    }
    if (g_hwnd_settings) InvalidateRect(g_hwnd_settings, NULL, FALSE);
    llm_model_list_free(&job->models);
    free(job->error);
    free(job);
}

void ui_settings_shutdown(void) {
    dropdown_close();
    if (g_hwnd_dropdown) { DestroyWindow(g_hwnd_dropdown); g_hwnd_dropdown = NULL; }
    if (g_hwnd_settings && IsWindow(g_hwnd_settings)) {
        DestroyWindow(g_hwnd_settings);
        g_hwnd_settings = NULL;
    }
    destroy_resources();
}
