#define GT_ENABLE_COMMON_CONTROLS_MANIFEST
#include "common.h"
#include "config.h"
#include "llm_client.h"
#include "clipboard_input.h"
#include "ui_draw.h"
#include "ui_popup.h"
#include "ui_settings.h"

#include <shellapi.h>
#include <commctrl.h>
#include <limits.h>
#include <process.h>

#define MAIN_WND_CLASS_W        L"GT_MainHiddenWnd"
#define ID_TRAY_ICON            1
#define ID_TIMER_REWRITE_SETTLE 301
#define ID_TIMER_SELECTION_SPACE 302
#define REWRITE_IME_SETTLE_MS   110
#define REWRITE_EDITOR_SETTLE_MS 65
#define SPACE_MAX_HOLD_MS       180
#define SELECTION_HOLD_MS       1300

typedef struct {
    LONG  seq;
    POINT pt;
    POINT selection_start;
    InputTarget target;
    bool  allow_copy;
    bool  from_shortcut;
    bool  auto_mode;
} TranslateJobArg;

typedef struct {
    InputTarget target;
    POINT anchor;
    wchar_t *error;
} RewriteStatusMsg;

typedef struct {
    InputTarget target;
    RewriteGesture gesture;
} RewriteJob;

static HINSTANCE g_hinst = NULL;
static HWND g_hwnd_main = NULL;
static HHOOK g_kb_hook = NULL;
static HHOOK g_ms_hook = NULL;
static HICON g_tray_icon = NULL;
static NOTIFYICONDATAW g_nid = {0};
static UINT g_wm_taskbar_created = 0;

/* Fast hook state (lock-free, main/hook thread only or Interlocked) */
static volatile LONG g_fast_triple_space_enabled = 1;
static volatile LONG g_fast_timeout_ms = 250;
static volatile LONG g_fast_selection_enabled = 1;
static volatile LONG g_fast_selection_auto_translate = 0;
static volatile LONG g_rewrite_busy = 0;
static volatile LONG g_translate_seq = 0;
static volatile LONG g_input_revision = 0;
static volatile LONG g_auto_selection_revision = LONG_MIN;
static bool g_translate_running = false;
static TranslateJobArg *g_translate_pending = NULL;

static int   g_space_count = 0;
static DWORD g_space_down_tick = 0;
static DWORD g_last_space_down_tick = 0;
static DWORD g_burst_start_tick = 0;
static DWORD g_last_alpha_tick = 0;
static bool  g_burst_after_alpha = false;
static bool  g_space_down = false;
static bool  g_space_aborted_hold = false;
static bool  g_rewrite_armed = false;
static InputTarget g_rewrite_target;

static HWND  g_selection_target = NULL;
static POINT g_selection_point;
static POINT g_selection_start;
static bool  g_selection_space_down = false;
static DWORD g_selection_down_tick = 0;
static InputTarget g_selection_hold_target;

static HWND    g_down_window = NULL;
static HWND    g_clicked_window = NULL;
static POINT   g_clicked_point;
static POINT   g_down_pt = {0, 0};
static DWORD   g_down_tick = 0;
static POINT   g_last_up_pt = {0, 0};
static DWORD   g_last_up_tick = 0;
static HWND    g_last_up_window = NULL;
static HCURSOR g_cursor_ibeam = NULL;

static void update_input_hooks(void);

static void sync_fast_hook_flags(void) {
    AppConfig cfg;
    config_get_snapshot(&cfg);
    InterlockedExchange(&g_fast_triple_space_enabled, cfg.triple_space_enabled ? 1 : 0);
    InterlockedExchange(&g_fast_timeout_ms, (LONG)cfg.triple_space_timeout_ms);
    InterlockedExchange(&g_fast_selection_enabled, cfg.selection_translate_enabled ? 1 : 0);
    InterlockedExchange(&g_fast_selection_auto_translate, cfg.selection_auto_translate ? 1 : 0);
    if (g_hwnd_main) update_input_hooks();
}

static bool is_local_endpoint(const char *url) {
    if (!url) return false;
    return (strstr(url, "127.0.0.1") != NULL ||
            strstr(url, "localhost") != NULL ||
            strstr(url, "::1") != NULL);
}

static void post_rewrite_status(InputTarget target, POINT pt, wchar_t *error) {
    RewriteStatusMsg *message = NULL;
    if (target.window || error) {
        message = malloc(sizeof(*message));
        if (message) *message = (RewriteStatusMsg){target, pt, error};
    }
    if (!PostMessageW(g_hwnd_main, WM_APP_REWRITE_STATUS, 0, (LPARAM)message) || !message) {
        free(error);
        free(message);
    }
}

static void post_translate_result(LONG seq, POINT pt, const char *title, const char *body) {
    TranslateResultMsg *m = (TranslateResultMsg *)calloc(1, sizeof(TranslateResultMsg));
    if (!m) return;
    m->seq = seq;
    m->anchor_pt = pt;
    m->title_utf8 = gt_strdup(title);
    m->body_utf8 = gt_strdup(body ? body : "");
    if (!PostMessageW(g_hwnd_main, WM_APP_TRANSLATE_DONE, 0, (LPARAM)m)) {
        free(m->title_utf8);
        free(m->body_utf8);
        free(m);
    }
}

static void run_rewrite(InputTarget target, RewriteGesture gesture) {
    AppConfig cfg;
    config_get_snapshot(&cfg);
    EditorSnapshot editor = {0};
    wchar_t *src_w = NULL;
    POINT end_pt = {0, 0};
    if (cfg.api_key[0] == '\0' && !is_local_endpoint(cfg.api_base_url)) goto done;
    if (!editor_capture(target, gesture, &editor, &src_w)) goto done;
    char *src_utf8 = wide_to_utf8_alloc(src_w);
    free(src_w);
    if (!src_utf8) goto done;

    bool anchored = editor_progress_anchor(&editor, &end_pt);
    if (anchored) post_rewrite_status(target, end_pt, NULL);
    char *out_utf8 = NULL;
    char *err_utf8 = NULL;
    bool ok = llm_request_sync(&cfg, cfg.rewrite_prompt, src_utf8, false, &out_utf8, &err_utf8);
    free(src_utf8);
    wchar_t *out_w = ok && out_utf8 ? utf8_to_wide_alloc(out_utf8) : NULL;
    free(out_utf8);
    bool write_failed = out_w && *out_w && !editor_replace(&editor, out_w);
    wchar_t *error = !ok && input_target_is_current(target)
        ? utf8_to_wide_alloc(err_utf8 ? err_utf8 : "模型请求失败。") : NULL;
    if (write_failed && editor.feishu_draft && input_target_is_current(target))
        error = gt_wcsdup(L"回填失败，请检查飞书输入框中的草稿。");
    if (error && !anchored) {
        RECT bounds;
        if (GetWindowRect(target.focus, &bounds)) end_pt = (POINT){bounds.left, bounds.bottom};
    }
    free(err_utf8);
    free(out_w);
    post_rewrite_status((InputTarget){0}, end_pt, error);

done:
    editor_snapshot_free(&editor);
    InterlockedExchange(&g_rewrite_busy, 0);
}

static unsigned __stdcall rewrite_worker_thread(void *arg) {
    RewriteJob job = *(RewriteJob *)arg;
    free(arg);
    run_rewrite(job.target, job.gesture);
    return 0;
}

static unsigned __stdcall translate_worker_thread(void *arg) {
    TranslateJobArg *job = (TranslateJobArg *)arg;
    wchar_t *sel_w = NULL;
    if (job->seq != InterlockedCompareExchange(&g_translate_seq, 0, 0)) goto done;
    bool auto_translated = job->from_shortcut && job->auto_mode &&
        job->target.observed_revision == InterlockedCompareExchange(&g_auto_selection_revision, 0, 0);

    TextSelection selection = capture_selected_text(job->target, job->selection_start,
                                                    job->allow_copy && !auto_translated, &sel_w);
    if (job->seq != InterlockedCompareExchange(&g_translate_seq, 0, 0)) goto done;
    if (selection != SELECTION_TEXT || auto_translated) goto done;
    if (job->auto_mode) {
        InterlockedExchange(&g_auto_selection_revision, job->target.observed_revision);
    }

    AppConfig cfg;
    config_get_snapshot(&cfg);

    if (cfg.api_key[0] == '\0' && !is_local_endpoint(cfg.api_base_url)) {
        post_translate_result(job->seq, job->pt, "未配置 API Key",
                              "请右键托盘图标 -> 打开设置，配置 OpenAI 或 Anthropic 接口与 API Key。");
        goto done;
    }

    post_translate_result(job->seq, job->pt, "译文", "...");

    char *sel_utf8 = wide_to_utf8_alloc(sel_w);
    if (!sel_utf8) {
        post_translate_result(job->seq, job->pt, "翻译失败", "选中文本编码转换失败。");
        goto done;
    }
    free(sel_w);
    sel_w = NULL;

    char *out_utf8 = NULL;
    char *err_utf8 = NULL;
    bool ok = llm_request_sync(&cfg, cfg.translate_prompt, sel_utf8, false, &out_utf8, &err_utf8);
    free(sel_utf8);

    if (job->seq == InterlockedCompareExchange(&g_translate_seq, 0, 0)) {
        if (ok && out_utf8) {
            post_translate_result(job->seq, job->pt, "译文", out_utf8);
        } else {
            post_translate_result(job->seq, job->pt, "翻译失败", err_utf8 ? err_utf8 : "请求失败");
        }
    }

    free(out_utf8);
    free(err_utf8);

done:
    free(sel_w);
    free(job);
    PostMessageW(g_hwnd_main, WM_APP_TRANSLATE_FINISHED, 0, 0);
    return 0;
}

static void launch_translate_job(TranslateJobArg *job) {
    uintptr_t th = _beginthreadex(NULL, 0, translate_worker_thread, job, 0, NULL);
    if (th) {
        g_translate_running = true;
        CloseHandle((HANDLE)th);
    } else {
        free(job);
    }
}

/* ---------------- Low-Level Hooks ---------------- */

static void disarm_pending_rewrite(void) {
    if (g_rewrite_armed) {
        g_rewrite_armed = false;
        PostMessageW(g_hwnd_main, WM_APP_CANCEL_REWRITE, 0, 0);
    }
}

static void clear_selection_shortcut(void) {
    g_selection_target = NULL;
    KillTimer(g_hwnd_main, ID_TIMER_SELECTION_SPACE);
}

static bool space_modifiers_held(void) {
    return GetAsyncKeyState(VK_CONTROL) < 0 ||
           GetAsyncKeyState(VK_MENU) < 0 ||
           GetAsyncKeyState(VK_SHIFT) < 0 ||
           GetAsyncKeyState(VK_LWIN) < 0 ||
           GetAsyncKeyState(VK_RWIN) < 0;
}

static bool replay_space_tap(const KBDLLHOOKSTRUCT *next_key) {
    INPUT keys[3] = {
        {.type = INPUT_KEYBOARD, .ki = {.wVk = VK_SPACE, .dwExtraInfo = MAGIC_EXTRA_INFO}},
        {.type = INPUT_KEYBOARD, .ki = {.wVk = VK_SPACE, .dwFlags = KEYEVENTF_KEYUP, .dwExtraInfo = MAGIC_EXTRA_INFO}}
    };
    if (next_key) {
        // Preserve the order when typing the next character before releasing Space.
        keys[2].type = INPUT_KEYBOARD;
        keys[2].ki.wVk = (WORD)next_key->vkCode;
        keys[2].ki.dwFlags = (next_key->flags & LLKHF_EXTENDED) ? KEYEVENTF_EXTENDEDKEY : 0;
        keys[2].ki.dwExtraInfo = MAGIC_EXTRA_INFO;
    }
    UINT count = next_key ? 3 : 2;
    return SendInput(count, keys, sizeof(INPUT)) == count;
}

static InputTarget shortcut_target(void) {
    InputTarget target = input_target_current(&g_input_revision);
    target.has_click = target.window && target.window == g_clicked_window;
    target.click = g_clicked_point;
    return target;
}

static void record_rewrite_tap(DWORD down_tick) {
    if (!g_fast_triple_space_enabled) return;
    InputTarget target = shortcut_target();
    DWORD gap = (DWORD)g_fast_timeout_ms;
    if (g_space_count > 0 && target.window == g_rewrite_target.window &&
        target.focus == g_rewrite_target.focus && down_tick - g_last_space_down_tick <= gap) {
        g_space_count++;
    } else {
        g_space_count = 1;
        g_burst_start_tick = down_tick;
        g_burst_after_alpha = g_last_alpha_tick != 0 && down_tick - g_last_alpha_tick <= 600;
    }
    g_last_space_down_tick = down_tick;
    g_rewrite_target = target;

    bool valid_3 = g_space_count == 3 && down_tick - g_burst_start_tick <= gap * 2;
    bool valid_4_ime = g_space_count == 4 && g_burst_after_alpha && down_tick - g_burst_start_tick <= gap * 3;
    if ((valid_3 || valid_4_ime) && !g_rewrite_busy) {
        g_rewrite_armed = true;
        PostMessageW(g_hwnd_main, WM_APP_ARM_REWRITE, g_space_count, 0);
    } else if (g_space_count >= 4 && !valid_4_ime) {
        disarm_pending_rewrite();
    }
}

static void queue_selected_translation(bool allow_copy, bool from_shortcut) {
    TranslateJobArg *job = (TranslateJobArg *)malloc(sizeof(TranslateJobArg));
    if (job) {
        job->pt = g_selection_point;
        job->selection_start = g_selection_start;
        job->allow_copy = allow_copy;
        job->from_shortcut = from_shortcut;
        job->auto_mode = g_fast_selection_auto_translate != 0;
        job->target = shortcut_target();
        if (job->target.window != g_selection_target) {
            free(job);
            return;
        }
        if (!PostMessageW(g_hwnd_main, WM_APP_START_TRANSLATE, 0, (LPARAM)job)) free(job);
    }
}

static bool selection_hold_is_current(void) {
    return g_selection_target && g_fast_selection_enabled && input_target_is_current(g_selection_hold_target);
}

static void finish_selection_hold(void) {
    if (selection_hold_is_current()) queue_selected_translation(true, true);
    clear_selection_shortcut();
    g_space_count = 0;
    disarm_pending_rewrite();
}

static bool handle_selection_space(WPARAM message, const KBDLLHOOKSTRUCT *key) {
    bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    if (g_selection_space_down) {
        if (key->vkCode == VK_SPACE) {
            if (!down) {
                g_selection_space_down = false;
                DWORD now = key->time ? key->time : GetTickCount();
                DWORD elapsed = now - g_selection_down_tick;
                if (elapsed >= SELECTION_HOLD_MS) {
                    finish_selection_hold();
                } else {
                    bool replay = selection_hold_is_current();
                    clear_selection_shortcut();
                    if (replay) {
                        InterlockedIncrement(&g_input_revision);
                        if (replay_space_tap(NULL) && elapsed <= SPACE_MAX_HOLD_MS)
                            record_rewrite_tap(g_selection_down_tick);
                        else
                            g_space_count = 0;
                    }
                }
            }
            // Keep swallowing auto-repeat and key-up after the hold fires or gets cancelled.
            return true;
        }
        if (down) {
            DWORD vk = key->vkCode;
            bool modifier = vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
                            vk == VK_LWIN || vk == VK_RWIN || (vk >= VK_LSHIFT && vk <= VK_RMENU);
            bool replay = message == WM_KEYDOWN && vk != VK_ESCAPE && !modifier &&
                          !space_modifiers_held() && selection_hold_is_current();
            clear_selection_shortcut();
            g_space_count = 0;
            disarm_pending_rewrite();
            if (replay && replay_space_tap(key)) {
                InterlockedIncrement(&g_input_revision);
                return true;
            }
        }
        return false;
    }

    if (!down || !g_selection_target) return false;
    InputTarget target = shortcut_target();
    if (!g_fast_selection_enabled || key->vkCode != VK_SPACE || message != WM_KEYDOWN ||
        space_modifiers_held() || g_space_down || !target.focus || target.window != g_selection_target ||
        !SetTimer(g_hwnd_main, ID_TIMER_SELECTION_SPACE, SELECTION_HOLD_MS, NULL)) {
        clear_selection_shortcut();
        return false;
    }
    g_selection_space_down = true;
    g_selection_down_tick = key->time ? key->time : GetTickCount();
    g_selection_hold_target = target;
    disarm_pending_rewrite();
    return true;
}

static LRESULT CALLBACK low_level_kb_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode != HC_ACTION) {
        return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
    }

    const KBDLLHOOKSTRUCT *kb = (const KBDLLHOOKSTRUCT *)lParam;
    if (kb->dwExtraInfo == MAGIC_EXTRA_INFO) {
        return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
    }

    if ((kb->flags & LLKHF_INJECTED) && kb->vkCode != VK_SPACE) {
        if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) InterlockedIncrement(&g_input_revision);
        if (kb->vkCode == VK_PACKET) {
            clear_selection_shortcut();
            g_space_count = 0;
            disarm_pending_rewrite();
        }
        return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
    }

    if (handle_selection_space(wParam, kb)) return 1;
    if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) InterlockedIncrement(&g_input_revision);
    if (!g_fast_triple_space_enabled && kb->vkCode != VK_ESCAPE) {
        return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
    }

    if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
        if (kb->vkCode == VK_SPACE && g_space_down) {
            DWORD now = kb->time ? kb->time : GetTickCount();
            g_space_down = false;
            if (g_space_aborted_hold) {
                g_space_aborted_hold = false;
                g_space_count = 0;
            } else {
                DWORD hold_ms = (DWORD)(now - g_space_down_tick);
                if (hold_ms > SPACE_MAX_HOLD_MS) {
                    g_space_count = 0;
                    disarm_pending_rewrite();
                } else {
                    record_rewrite_tap(g_space_down_tick);
                }
            }
        }
        return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
    }

    if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
        if (kb->vkCode == VK_ESCAPE) {
            if (g_rewrite_busy || g_translate_running || (ui_card_is_visible() && !ui_card_is_pinned())) {
                PostMessageW(g_hwnd_main, WM_APP_HIDE_POPUPS, 0, 0);
            }
            g_space_count = 0;
            disarm_pending_rewrite();
            return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
        }

        bool mod_held = space_modifiers_held();

        if (kb->vkCode == VK_SPACE && !mod_held && wParam == WM_KEYDOWN) {
            DWORD now = kb->time ? kb->time : GetTickCount();
            if (g_space_down) {
                /* Key repeat while holding Spacebar must not trigger rewrite */
                g_space_aborted_hold = true;
                g_space_count = 0;
                disarm_pending_rewrite();
            } else {
                g_space_down = true;
                g_space_aborted_hold = false;
                g_space_down_tick = now;
            }
        } else {
            if (!mod_held && kb->vkCode >= 'A' && kb->vkCode <= 'Z') {
                g_last_alpha_tick = kb->time ? kb->time : GetTickCount();
            }
            g_space_count = 0;
            g_space_aborted_hold = false;
            disarm_pending_rewrite();
        }
    }

    return CallNextHookEx(g_kb_hook, nCode, wParam, lParam);
}

static void track_selection_release(POINT point, DWORD now) {
    HWND started = g_down_window;
    g_down_window = NULL;
    if (!started || !g_fast_selection_enabled || started != GetForegroundWindow()) return;

    int dx = abs(point.x - g_down_pt.x);
    int dy = abs(point.y - g_down_pt.y);
    bool dragged = (dx >= 6 || dy >= 6) && (now - g_down_tick <= 15000);
    bool double_clicked = !dragged && started == g_last_up_window &&
                          (now - g_last_up_tick <= GetDoubleClickTime()) &&
                          abs(point.x - g_last_up_pt.x) <= 6 &&
                          abs(point.y - g_last_up_pt.y) <= 6;
    g_last_up_window = started;
    g_last_up_pt = point;
    g_last_up_tick = now;
    if (!dragged && !double_clicked) return;

    g_selection_target = started;
    g_selection_point = point;
    g_selection_start = g_down_pt;
    if (g_fast_selection_auto_translate) {
        CURSORINFO cursor = {sizeof(cursor)};
        bool text_cursor = GetCursorInfo(&cursor) && cursor.hCursor == g_cursor_ibeam;
        queue_selected_translation(text_cursor, false);
    }
}

static LRESULT CALLBACK low_level_ms_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode != HC_ACTION) {
        return CallNextHookEx(g_ms_hook, nCode, wParam, lParam);
    }

    const MSLLHOOKSTRUCT *ms = (const MSLLHOOKSTRUCT *)lParam;
    if (wParam == WM_LBUTTONDOWN) {
        g_clicked_window = GetAncestor(WindowFromPoint(ms->pt), GA_ROOT);
        g_clicked_point = ms->pt;
    }
    if (ms->flags & LLMHF_INJECTED) {
        return CallNextHookEx(g_ms_hook, nCode, wParam, lParam);
    }

    if (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN || wParam == WM_MBUTTONDOWN) {
        InterlockedIncrement(&g_input_revision);
        g_down_window = NULL;
        clear_selection_shortcut();
        g_space_count = 0;
        disarm_pending_rewrite();
        HWND hPt = WindowFromPoint(ms->pt);
        bool in_popup = ui_is_popup_window(hPt) || ui_settings_is_own_window(hPt);
        if (!in_popup) {
            PostMessageW(g_hwnd_main, WM_APP_HIDE_POPUPS, 0, 0);
        }
        if (wParam == WM_LBUTTONDOWN && !in_popup) {
            DWORD pid = 0;
            HWND root = GetAncestor(hPt, GA_ROOT);
            if (root) GetWindowThreadProcessId(root, &pid);
            POINT client_point = ms->pt;
            RECT client_area;
            if (pid && pid != GetCurrentProcessId() &&
                GetClientRect(root, &client_area) && ScreenToClient(root, &client_point) &&
                PtInRect(&client_area, client_point)) {
                g_down_window = root;
                g_down_pt = ms->pt;
                g_down_tick = ms->time ? ms->time : GetTickCount();
            }
        }
    } else if (wParam == WM_LBUTTONUP) {
        track_selection_release(ms->pt, ms->time ? ms->time : GetTickCount());
    }

    return CallNextHookEx(g_ms_hook, nCode, wParam, lParam);
}

static void clear_translate_queue(void) {
    InterlockedIncrement(&g_translate_seq);
    free(g_translate_pending);
    g_translate_pending = NULL;
}

static void update_input_hooks(void) {
    if (!g_fast_triple_space_enabled) {
        disarm_pending_rewrite();
        g_space_count = 0;
        g_space_down = false;
        InterlockedIncrement(&g_input_revision);
    }
    if (!g_fast_selection_enabled) {
        clear_selection_shortcut();
        clear_translate_queue();
        g_down_window = NULL;
        g_last_up_window = NULL;
    }
    if (g_fast_triple_space_enabled || g_fast_selection_enabled) {
        if (!g_kb_hook) g_kb_hook = SetWindowsHookExW(WH_KEYBOARD_LL, low_level_kb_proc, g_hinst, 0);
        if (!g_ms_hook) g_ms_hook = SetWindowsHookExW(WH_MOUSE_LL, low_level_ms_proc, g_hinst, 0);
        if (!g_kb_hook || !g_ms_hook) {
            MessageBoxW(g_hwnd_main, L"全局快捷键无法启用。", GT_APP_NAME_W, MB_ICONERROR | MB_OK);
        }
        return;
    }
    if (g_kb_hook) UnhookWindowsHookEx(g_kb_hook);
    if (g_ms_hook) UnhookWindowsHookEx(g_ms_hook);
    g_kb_hook = NULL;
    g_ms_hook = NULL;
    g_selection_space_down = false;
}

static bool ime_may_consume_space(HWND focus) {
    if (!g_burst_after_alpha) return false;
    DWORD thread = GetWindowThreadProcessId(focus, NULL);
    LANGID language = PRIMARYLANGID(LOWORD((ULONG_PTR)GetKeyboardLayout(thread)));
    return language == LANG_CHINESE || language == LANG_JAPANESE || language == LANG_KOREAN;
}

static void start_rewrite(void) {
    KillTimer(g_hwnd_main, ID_TIMER_REWRITE_SETTLE);
    if (!g_rewrite_armed) return;
    g_rewrite_armed = false;
    bool ime_confirmation = g_space_count == 3 && ime_may_consume_space(g_rewrite_target.focus);
    g_space_count = 0;
    if (!g_rewrite_target.focus || ui_is_popup_window(g_rewrite_target.window) ||
        ui_settings_is_own_window(g_rewrite_target.window) ||
        InterlockedCompareExchange(&g_rewrite_busy, 1, 0) != 0) return;

    RewriteJob *job = malloc(sizeof(*job));
    if (job) {
        *job = (RewriteJob){g_rewrite_target, ime_confirmation ? REWRITE_IME : REWRITE_TYPED};
        uintptr_t worker = _beginthreadex(NULL, 0, rewrite_worker_thread, job, 0, NULL);
        if (worker) {
            CloseHandle((HANDLE)worker);
            return;
        }
        free(job);
    }
    InterlockedExchange(&g_rewrite_busy, 0);
}

static void save_tray_settings(const AppConfig *cfg) {
    if (config_update_and_save(cfg)) {
        sync_fast_hook_flags();
        ui_settings_sync_external_toggles();
    } else {
        MessageBoxW(g_hwnd_main, L"设置保存失败。", GT_APP_NAME_W, MB_ICONERROR | MB_OK);
    }
}

/* ---------------- Tray Icon & Soft Menu ---------------- */

static void add_tray_icon(HWND hwnd) {
    memset(&g_nid, 0, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = ID_TRAY_ICON;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAYICON;
    g_nid.hIcon = g_tray_icon;
    wcscpy(g_nid.szTip, GT_APP_NAME_W);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == g_wm_taskbar_created && g_wm_taskbar_created != 0) {
        add_tray_icon(hwnd);
        return 0;
    }

    switch (msg) {
        case WM_APP_TRAYICON:
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                POINT pt;
                GetCursorPos(&pt);
                ui_tray_menu_show(pt);
            } else if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                ui_tray_menu_hide();
                ui_settings_show();
            }
            return 0;

        case WM_APP_OPEN_SETTINGS:
            ui_settings_show();
            return 0;

        case WM_APP_HIDE_POPUPS:
            clear_translate_queue();
            ui_dots_hide();
            ui_card_hide(false);
            return 0;

        case WM_APP_ARM_REWRITE: {
            // The hook sees key-up before an asynchronous editor publishes the inserted spaces.
            UINT delay = wParam == 3 && ime_may_consume_space(g_rewrite_target.focus)
                       ? REWRITE_IME_SETTLE_MS : REWRITE_EDITOR_SETTLE_MS;
            if (g_rewrite_armed && SetTimer(hwnd, ID_TIMER_REWRITE_SETTLE, delay, NULL)) return 0;
            start_rewrite();
            return 0;
        }

        case WM_APP_CANCEL_REWRITE:
            KillTimer(hwnd, ID_TIMER_REWRITE_SETTLE);
            return 0;

        case WM_TIMER:
            if (wParam == ID_TIMER_SELECTION_SPACE) {
                if (g_selection_space_down && GetTickCount() - g_selection_down_tick >= SELECTION_HOLD_MS)
                    finish_selection_hold();
                return 0;
            }
            if (wParam == ID_TIMER_REWRITE_SETTLE) {
                if (!g_space_down || GetTickCount() - g_space_down_tick > SPACE_MAX_HOLD_MS) {
                    start_rewrite();
                }
                return 0;
            }
            break;

        case WM_APP_START_TRANSLATE: {
            TranslateJobArg *job = (TranslateJobArg *)lParam;
            if (!g_fast_selection_enabled) free(job);
            else {
                job->seq = (job->from_shortcut && job->auto_mode)
                    ? InterlockedCompareExchange(&g_translate_seq, 0, 0)
                    : InterlockedIncrement(&g_translate_seq);
                if (g_translate_running) {
                    free(g_translate_pending);
                    g_translate_pending = job;
                } else {
                    launch_translate_job(job);
                }
            }
            return 0;
        }

        case WM_APP_TRANSLATE_FINISHED: {
            g_translate_running = false;
            TranslateJobArg *job = g_translate_pending;
            g_translate_pending = NULL;
            if (job) launch_translate_job(job);
            return 0;
        }

        case WM_APP_REWRITE_STATUS: {
            RewriteStatusMsg *m = (RewriteStatusMsg *)lParam;
            if (!m) {
                ui_dots_hide();
                return 0;
            }
            if (m->error) {
                ui_dots_hide();
                ui_card_show(m->anchor, L"转写失败", m->error, false);
            } else {
                ui_dots_show(m->target, m->anchor);
            }
            free(m->error);
            free(m);
            return 0;
        }

        case WM_APP_TRANSLATE_DONE: {
            TranslateResultMsg *m = (TranslateResultMsg *)lParam;
            if (!m) return 0;
            if (m->seq == InterlockedCompareExchange(&g_translate_seq, 0, 0)) {
                wchar_t *title_w = utf8_to_wide_alloc(m->title_utf8);
                wchar_t *body_w = utf8_to_wide_alloc(m->body_utf8);
                bool is_loading = (m->body_utf8 && strcmp(m->body_utf8, "...") == 0);
                ui_card_show(m->anchor_pt, title_w, body_w, is_loading);
                free(title_w);
                free(body_w);
            }
            free(m->title_utf8);
            free(m->body_utf8);
            free(m);
            return 0;
        }

        case WM_APP_TEST_API_DONE: {
            TestApiResultMsg *res = (TestApiResultMsg *)lParam;
            if (!res) return 0;
            ui_settings_on_test_done(res);
            free(res->message_utf8);
            free(res);
            return 0;
        }

        case WM_APP_MODELS_DONE:
            ui_settings_on_models_done(lParam);
            return 0;

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            AppConfig cfg;
            switch (id) {
                case IDM_TOGGLE_TRIPLE_SPACE:
                    config_get_snapshot(&cfg);
                    cfg.triple_space_enabled = !cfg.triple_space_enabled;
                    save_tray_settings(&cfg);
                    return 0;

                case IDM_TOGGLE_SELECTION:
                    config_get_snapshot(&cfg);
                    cfg.selection_translate_enabled = !cfg.selection_translate_enabled;
                    save_tray_settings(&cfg);
                    return 0;

                case IDM_TOGGLE_AUTO_TRANS:
                    config_get_snapshot(&cfg);
                    if (cfg.selection_translate_enabled) {
                        cfg.selection_auto_translate = !cfg.selection_auto_translate;
                        save_tray_settings(&cfg);
                    }
                    return 0;

                case IDM_OPEN_SETTINGS:
                    ui_settings_show();
                    return 0;

                case IDM_OPEN_CONFIG_FILE: {
                    wchar_t path[MAX_PATH] = {0};
                    config_get_file_path_w(path, MAX_PATH);
                    if (path[0] != L'\0') {
                        ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
                    }
                    return 0;
                }

                case IDM_EXIT:
                    DestroyWindow(hwnd);
                    return 0;
            }
            break;
        }

        case WM_DESTROY:
            Shell_NotifyIconW(NIM_DELETE, &g_nid);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void init_dpi_awareness(void) {
    typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        PFN_SetProcessDpiAwarenessContext fn =
            (PFN_SetProcessDpiAwarenessContext)GetProcAddress(hUser, "SetProcessDpiAwarenessContext");
        if (fn && fn((HANDLE)(INT_PTR)-4)) { /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
            return;
        }
        typedef BOOL (WINAPI *PFN_SetProcessDPIAware)(void);
        PFN_SetProcessDPIAware fn2 = (PFN_SetProcessDPIAware)GetProcAddress(hUser, "SetProcessDPIAware");
        if (fn2) fn2();
    }
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    (void)nCmdShow;

    if (wcscmp(lpCmdLine, L"--remove-startup") == 0)
        return config_set_startup_enabled(false) ? 0 : 1;
    if (wcscmp(lpCmdLine, L"--refresh-startup") == 0)
        return !config_startup_enabled() || config_set_startup_enabled(true) ? 0 : 1;
    bool start_silent = wcsstr(lpCmdLine, L"--silent") || wcsstr(lpCmdLine, L"--background");

    wchar_t desk_name[64] = L"Default";
    HDESK hDesk = GetThreadDesktop(GetCurrentThreadId());
    if (hDesk) {
        GetUserObjectInformationW(hDesk, UOI_NAME, desk_name, sizeof(desk_name), NULL);
    }
    for (size_t i = 0; desk_name[i]; i++) {
        if (desk_name[i] == L'\\' || desk_name[i] == L'/') desk_name[i] = L'_';
    }
    wchar_t mutex_name[128];
    _snwprintf(mutex_name, 128, L"Local\\GlobalTranscriber_Mutex_%s", desk_name);
    mutex_name[127] = L'\0';

    HANDLE hMutex = CreateMutexW(NULL, TRUE, mutex_name);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = start_silent ? NULL : FindWindowW(MAIN_WND_CLASS_W, NULL);
        if (existing) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(existing, WM_APP_OPEN_SETTINGS, 0, 0);
        }
        CloseHandle(hMutex);
        return 0;
    }

    init_dpi_awareness();

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES };
    InitCommonControlsEx(&icc);

    g_hinst = hInstance;
    g_cursor_ibeam = LoadCursorW(NULL, IDC_IBEAM);

    config_init();
    sync_fast_hook_flags();

    g_wm_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.lpszClassName = MAIN_WND_CLASS_W;
    if (!RegisterClassExW(&wc)) {
        if (hMutex) CloseHandle(hMutex);
        config_shutdown();
        return 1;
    }

    g_hwnd_main = CreateWindowExW(0, MAIN_WND_CLASS_W, GT_APP_NAME_W,
                                  0, 0, 0, 0, 0, NULL, NULL, hInstance, NULL);
    if (!g_hwnd_main) {
        if (hMutex) CloseHandle(hMutex);
        config_shutdown();
        return 1;
    }

    ui_popup_init(hInstance, g_hwnd_main);
    ui_settings_init(hInstance, g_hwnd_main, sync_fast_hook_flags);

    g_tray_icon = ui_create_app_icon(GetSystemMetrics(SM_CXSMICON));
    add_tray_icon(g_hwnd_main);

    update_input_hooks();

    if (!start_silent) {
        ui_settings_show();
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        HWND hDlg = ui_settings_get_hwnd();
        if (hDlg) {
            if (msg.message == WM_KEYDOWN && ui_settings_handle_key(&msg)) {
                continue;
            }
            if (IsDialogMessageW(hDlg, &msg)) {
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_kb_hook) UnhookWindowsHookEx(g_kb_hook);
    if (g_ms_hook) UnhookWindowsHookEx(g_ms_hook);
    free(g_translate_pending);
    ui_settings_shutdown();
    ui_popup_shutdown();
    if (g_tray_icon) DestroyIcon(g_tray_icon);
    config_shutdown();
    if (hMutex) CloseHandle(hMutex);
    return (int)msg.wParam;
}
