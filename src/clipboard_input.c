#define COBJMACROS
#include "clipboard_input.h"
#include <ole2.h>
#include <oleacc.h>
#include <uiautomationclient.h>
#include <wchar.h>
#include <math.h>

#define MAX_EDITOR_TEXT (256 * 1024)
#define EDIT_TIMEOUT_MS 150
#define CLIPBOARD_COPY_MS 180
#define CAGE_CLIPBOARD_MS 900
#define ASYNC_PASTE_SETTLE_MS 200
#define REWRITE_UPDATE_MS 200
#define MAX_CLIPBOARD_BYTES (32u * 1024u * 1024u)
#define MAX_TYPED_REWRITE 4096

static SRWLOCK g_clipboard_lock = SRWLOCK_INIT;

typedef enum {
    COPY_SELECTION,
    COPY_EDITOR,
    COPY_EDITOR_FOR_PASTE
} CopyMode;

static bool send_control_shortcut(WORD key);
static void collapse_selection(InputTarget target);
static wchar_t *copy_target_text(InputTarget target, WORD key, CopyMode mode, const wchar_t *expected,
                                 DWORD timeout);
static bool paste_editor_text(InputTarget target, const wchar_t *text, bool async_reader);
static UINT type_editor_text(const wchar_t *text);
static bool same_editor_text(const wchar_t *a, const wchar_t *b);
static wchar_t *read_accessible_selection(IUIAutomationElement *element, const POINT *origin, bool *empty);

InputTarget input_target_current(volatile LONG *revision) {
    GUITHREADINFO info = {0};
    info.cbSize = sizeof(info);
    HWND window = GetForegroundWindow();
    GetGUIThreadInfo(0, &info);
    InputTarget target = {window, info.hwndFocus, revision,
                          InterlockedCompareExchange(revision, 0, 0)};
    return target;
}

bool input_target_is_current(InputTarget target) {
    InputTarget current = input_target_current(target.revision);
    return target.window && target.focus && current.window == target.window &&
           current.focus == target.focus && current.observed_revision == target.observed_revision;
}

static int native_edit_kind(HWND focus) {
    wchar_t cls[128];
    if (!RealGetWindowClassW(focus, cls, ARRAYSIZE(cls))) return 0;
    if (_wcsicmp(cls, L"Edit") == 0) return 1;
    if (_wcsicmp(cls, L"RichEdit20W") == 0 || _wcsicmp(cls, L"RICHEDIT50W") == 0 ||
        _wcsicmp(cls, L"RichEdit20A") == 0 || _wcsicmp(cls, L"RichEdit60W") == 0 ||
        _wcsicmp(cls, L"RichEditD2DPT") == 0 || _wcsicmp(cls, L"RichEditD2D") == 0) return 2;
    return 0;
}

static bool terminal_window(HWND window) {
    static const wchar_t *classes[] = {
        L"ConsoleWindowClass", L"CASCADIA_HOSTING_WINDOW_CLASS", L"VirtualConsoleClass",
        L"mintty", L"PuTTY", L"org.wezfurlong.wezterm", L"Alacritty"
    };
    wchar_t cls[128];
    if (!GetClassNameW(window, cls, ARRAYSIZE(cls))) return false;
    for (size_t i = 0; i < ARRAYSIZE(classes); i++) {
        if (_wcsicmp(cls, classes[i]) == 0) return true;
    }
    return false;
}

static bool cage_window(HWND window) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[MAX_PATH];
    DWORD length = ARRAYSIZE(path);
    bool found = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    if (!found) return false;
    const wchar_t *name = wcsrchr(path, L'\\');
    return name && _wcsicmp(name + 1, L"Cage.exe") == 0;
}

static bool edit_message(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                         DWORD_PTR *result) {
    return SendMessageTimeoutW(edit, message, wparam, lparam, SMTO_ABORTIFHUNG | SMTO_BLOCK,
                               EDIT_TIMEOUT_MS, result) != 0;
}

static wchar_t *read_edit(HWND edit) {
    DWORD_PTR size, length;
    if (!edit_message(edit, WM_GETTEXTLENGTH, 0, 0, &size) ||
        size == 0 || size > MAX_EDITOR_TEXT) return NULL;
    wchar_t *text = malloc((size + 1) * sizeof(*text));
    if (!text) return NULL;
    if (!edit_message(edit, WM_GETTEXT, size + 1, (LPARAM)text, &length) || !length) {
        free(text);
        return NULL;
    }
    return text;
}

static IUIAutomation *make_automation(void) {
    IUIAutomation2 *automation = NULL;
    if (FAILED(CoCreateInstance(&CLSID_CUIAutomation8, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IUIAutomation2, (void **)&automation))) return NULL;
    IUIAutomation2_put_ConnectionTimeout(automation, EDIT_TIMEOUT_MS);
    IUIAutomation2_put_TransactionTimeout(automation, EDIT_TIMEOUT_MS);
    IUIAutomation2_put_AutoSetFocus(automation, FALSE);
    return (IUIAutomation *)automation;
}

static IUIAutomationElement *focused_element(IUIAutomation *automation, bool *password) {
    IUIAutomationElement *element = NULL;
    if (FAILED(IUIAutomation_GetFocusedElement(automation, &element)) || !element) return NULL;
    BOOL hidden;
    if (FAILED(IUIAutomationElement_get_CurrentIsPassword(element, &hidden)) || hidden) {
        *password = true;
        IUIAutomationElement_Release(element);
        return NULL;
    }
    return element;
}

static IUIAutomationValuePattern *editable_value(IUIAutomationElement *element) {
    IUIAutomationValuePattern *value = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(element, UIA_ValuePatternId,
                    &IID_IUIAutomationValuePattern, (void **)&value)) || !value) return NULL;
    BOOL readonly;
    if (FAILED(IUIAutomationValuePattern_get_CurrentIsReadOnly(value, &readonly)) || readonly) {
        IUIAutomationValuePattern_Release(value);
        return NULL;
    }
    return value;
}

static wchar_t *copy_bstr(BSTR text) {
    UINT length = SysStringLen(text);
    wchar_t *copy = length > 0 && length <= MAX_EDITOR_TEXT ? gt_wcsdup(text) : NULL;
    SysFreeString(text);
    return copy;
}

static IUIAutomationTextPattern *editor_text_pattern(IUIAutomationElement *element) {
    IUIAutomationTextPattern *pattern = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(element, UIA_TextPatternId,
                    &IID_IUIAutomationTextPattern, (void **)&pattern)) || !pattern) return NULL;
    return pattern;
}

static IUIAutomationTextRange *editor_text_range(IUIAutomationElement *element) {
    IUIAutomationTextPattern *pattern = editor_text_pattern(element);
    if (!pattern) return NULL;
    IUIAutomationTextRange *range = NULL;
    IUIAutomationTextPattern_get_DocumentRange(pattern, &range);
    IUIAutomationTextPattern_Release(pattern);
    return range;
}

static IUIAutomationTextRange *single_selected_range(IUIAutomationTextPattern *pattern, bool *empty) {
    IUIAutomationTextRangeArray *ranges = NULL;
    if (FAILED(IUIAutomationTextPattern_GetSelection(pattern, &ranges)) || !ranges) return NULL;
    IUIAutomationTextRange *range = NULL;
    int count;
    if (SUCCEEDED(IUIAutomationTextRangeArray_get_Length(ranges, &count))) {
        if (count == 1) IUIAutomationTextRangeArray_GetElement(ranges, 0, &range);
        if (empty && count == 0) *empty = true;
    }
    IUIAutomationTextRangeArray_Release(ranges);
    return range;
}

static bool range_is_editable(IUIAutomationTextRange *range) {
    VARIANT readonly;
    VariantInit(&readonly);
    bool editable = SUCCEEDED(IUIAutomationTextRange_GetAttributeValue(
                        range, UIA_IsReadOnlyAttributeId, &readonly)) &&
                    readonly.vt == VT_BOOL && readonly.boolVal == VARIANT_FALSE;
    VariantClear(&readonly);
    return editable;
}

static wchar_t *read_element_text(IUIAutomationElement *element) {
    IUIAutomationValuePattern *value = editable_value(element);
    if (value) {
        BSTR text = NULL;
        IUIAutomationValuePattern_get_CurrentValue(value, &text);
        IUIAutomationValuePattern_Release(value);
        wchar_t *copy = copy_bstr(text);
        if (copy) return copy;
    }

    IUIAutomationTextRange *range = editor_text_range(element);
    if (!range) return NULL;
    BSTR text = NULL;
    if (range_is_editable(range)) {
        IUIAutomationTextRange_GetText(range, MAX_EDITOR_TEXT + 1, &text);
    }
    IUIAutomationTextRange_Release(range);
    return copy_bstr(text);
}

static bool is_shortcut_editor(IUIAutomationElement *element) {
    BOOL focused = FALSE, enabled = FALSE;
    if (FAILED(IUIAutomationElement_get_CurrentHasKeyboardFocus(element, &focused)) || !focused ||
        FAILED(IUIAutomationElement_get_CurrentIsEnabled(element, &enabled)) || !enabled) return false;

    VARIANT readonly;
    VariantInit(&readonly);
    HRESULT property = IUIAutomationElement_GetCurrentPropertyValueEx(
        element, UIA_ValueIsReadOnlyPropertyId, TRUE, &readonly);
    bool known = SUCCEEDED(property) && readonly.vt == VT_BOOL;
    bool editable = known && readonly.boolVal == VARIANT_FALSE;
    VariantClear(&readonly);
    if (known) return editable;

    CONTROLTYPEID type;
    if (SUCCEEDED(IUIAutomationElement_get_CurrentControlType(element, &type)) &&
        type == UIA_EditControlTypeId) return true;

    IUIAutomationLegacyIAccessiblePattern *legacy = NULL;
    if (SUCCEEDED(IUIAutomationElement_GetCurrentPatternAs(element, UIA_LegacyIAccessiblePatternId,
            &IID_IUIAutomationLegacyIAccessiblePattern, (void **)&legacy)) && legacy) {
        DWORD role = 0, state = 0;
        bool text_role = SUCCEEDED(IUIAutomationLegacyIAccessiblePattern_get_CurrentRole(legacy, &role)) &&
                         role == ROLE_SYSTEM_TEXT &&
                         SUCCEEDED(IUIAutomationLegacyIAccessiblePattern_get_CurrentState(legacy, &state));
        IUIAutomationLegacyIAccessiblePattern_Release(legacy);
        if (text_role) return !(state & (STATE_SYSTEM_READONLY | STATE_SYSTEM_PROTECTED | STATE_SYSTEM_UNAVAILABLE));
    }

    IUIAutomationTextRange *range = editor_text_range(element);
    if (!range) return false;
    editable = range_is_editable(range);
    IUIAutomationTextRange_Release(range);
    return editable;
}

// Rich text editors put invisible caret placeholders around their editable text.
static const wchar_t editor_fillers[] = L"\u2060\u200b\ufeff";
static const wchar_t editor_tail[] = L" \t\r\n\u00a0\u3000\u2060\u200b\ufeff";

static size_t before_trigger_spaces(const wchar_t *text, size_t *spaces) {
    size_t end = wcslen(text);
    *spaces = 0;
    while (end && wcschr(editor_fillers, text[end - 1])) end--;
    if (end && text[end - 1] == L'\n') end--;
    if (end && text[end - 1] == L'\r') end--;
    size_t pos = end;
    while (pos) {
        wchar_t ch = text[pos - 1];
        if (ch == L' ' || ch == 0x00A0 || ch == 0x3000) (*spaces)++;
        else if (!wcschr(editor_fillers, ch)) break;
        pos--;
    }
    return pos;
}

bool strip_verified_triple_spaces(wchar_t *text) {
    size_t spaces;
    size_t pos = before_trigger_spaces(text, &spaces);
    if (spaces < 3) return false;
    while (pos && text[pos - 1] == L'\t') pos--;
    if (!pos) return false;
    text[pos] = L'\0';
    return true;
}

static bool caret_at_draft_end(const EditorSnapshot *snapshot) {
    if (!snapshot->element) {
        DWORD first = 0, last = 0;
        DWORD_PTR result;
        return !snapshot->copied_draft && edit_message(snapshot->target.focus, EM_GETSEL,
               (WPARAM)&first, (LPARAM)&last, &result) && first == last && last == wcslen(snapshot->original);
    }
    IUIAutomationTextPattern *pattern = editor_text_pattern(snapshot->element);
    if (!pattern) return false;
    IUIAutomationTextRange *sel = single_selected_range(pattern, NULL), *doc = NULL;
    int span, end;
    bool at_end = sel && SUCCEEDED(IUIAutomationTextPattern_get_DocumentRange(pattern, &doc)) && doc &&
        SUCCEEDED(IUIAutomationTextRange_CompareEndpoints(sel, TextPatternRangeEndpoint_Start,
                  sel, TextPatternRangeEndpoint_End, &span)) && span == 0 &&
        SUCCEEDED(IUIAutomationTextRange_CompareEndpoints(sel, TextPatternRangeEndpoint_End,
                  doc, TextPatternRangeEndpoint_End, &end)) && end == 0;
    if (sel) IUIAutomationTextRange_Release(sel);
    if (doc) IUIAutomationTextRange_Release(doc);
    IUIAutomationTextPattern_Release(pattern);
    return at_end;
}

static bool has_rewrite_source(wchar_t *source, RewriteGesture gesture, const EditorSnapshot *snapshot) {
    if (!source) return false;
    size_t leading = wcsspn(source, editor_fillers);
    if (leading) memmove(source, source + leading, (wcslen(source + leading) + 1) * sizeof(*source));
    if (!strip_verified_triple_spaces(source)) {
        if (gesture == REWRITE_IME || snapshot->copied_draft || !caret_at_draft_end(snapshot)) return false;
    }
    size_t end = wcslen(source);
    while (end && wcschr(editor_tail, source[end - 1])) end--;
    source[end] = L'\0';
    return end != 0;
}

static bool has_keyboard_editor_caret(HWND focus) {
    GUITHREADINFO info = {sizeof(info)};
    DWORD_PTR code;
    return GetGUIThreadInfo(GetWindowThreadProcessId(focus, NULL), &info) &&
           info.hwndFocus == focus && info.hwndCaret == focus && info.rcCaret.bottom > info.rcCaret.top &&
           edit_message(focus, WM_GETDLGCODE, 0, 0, &code) && (code & DLGC_WANTCHARS);
}

static IUIAutomationElement *edit_at_point(IUIAutomation *automation, HWND window, POINT point) {
    if (GetAncestor(WindowFromPoint(point), GA_ROOT) != window) return NULL;
    IUIAutomationTreeWalker *walker = NULL;
    if (FAILED(IUIAutomation_get_ControlViewWalker(automation, &walker)) || !walker) return NULL;
    IUIAutomationElement *element = NULL;
    IUIAutomation_ElementFromPoint(automation, point, &element);
    while (element) {
        CONTROLTYPEID type = 0;
        BOOL password = TRUE, enabled = FALSE;
        if (FAILED(IUIAutomationElement_get_CurrentIsPassword(element, &password)) || password) {
            IUIAutomationElement_Release(element);
            element = NULL;
            break;
        }
        IUIAutomationElement_get_CurrentControlType(element, &type);
        if (type == UIA_EditControlTypeId &&
            SUCCEEDED(IUIAutomationElement_get_CurrentIsEnabled(element, &enabled)) && enabled) {
            IUIAutomationValuePattern *value = editable_value(element);
            if (value) {
                IUIAutomationValuePattern_Release(value);
                break;
            }
            IUIAutomationTextRange *range = editor_text_range(element);
            bool editable = range && range_is_editable(range);
            if (range) IUIAutomationTextRange_Release(range);
            if (editable) break;
        }
        IUIAutomationElement *parent = NULL;
        if (type != UIA_WindowControlTypeId && type != UIA_DocumentControlTypeId)
            IUIAutomationTreeWalker_GetParentElement(walker, element, &parent);
        IUIAutomationElement_Release(element);
        element = parent;
    }
    IUIAutomationTreeWalker_Release(walker);
    return element;
}

static IUIAutomationElement *editor_under_caret_or_click(IUIAutomation *automation, InputTarget target) {
    GUITHREADINFO info = {sizeof(info)};
    if (GetGUIThreadInfo(GetWindowThreadProcessId(target.focus, NULL), &info) && info.hwndCaret &&
        info.rcCaret.bottom > info.rcCaret.top) {
        POINT pt = {info.rcCaret.left, (info.rcCaret.top + info.rcCaret.bottom) / 2};
        if (ClientToScreen(info.hwndCaret, &pt)) {
            IUIAutomationElement *edit = edit_at_point(automation, target.window, pt);
            if (edit) return edit;
        }
    }
    POINT pt = target.click;
    if (target.has_click || GetCursorPos(&pt)) {
        IUIAutomationElement *edit = edit_at_point(automation, target.window, pt);
        if (edit) return edit;
    }
    // Keyboard navigation can focus an embedded edit even when GetFocusedElement returns its host or nothing.
    IUIAutomationElement *root = NULL, *edit = NULL;
    IUIAutomationCondition *focus = NULL, *type = NULL, *condition = NULL;
    VARIANT flag = {.vt = VT_BOOL}, id = {.vt = VT_I4};
    flag.boolVal = VARIANT_TRUE;
    id.lVal = UIA_EditControlTypeId;
    if (SUCCEEDED(IUIAutomation_ElementFromHandle(automation, target.window, &root)) && root &&
        SUCCEEDED(IUIAutomation_CreatePropertyCondition(automation, UIA_HasKeyboardFocusPropertyId, flag, &focus)) &&
        SUCCEEDED(IUIAutomation_CreatePropertyCondition(automation, UIA_ControlTypePropertyId, id, &type)) &&
        SUCCEEDED(IUIAutomation_CreateAndCondition(automation, focus, type, &condition))) {
        IUIAutomationElement_FindFirst(root, TreeScope_Descendants, condition, &edit);
    }
    if (condition) IUIAutomationCondition_Release(condition);
    if (type) IUIAutomationCondition_Release(type);
    if (focus) IUIAutomationCondition_Release(focus);
    if (root) IUIAutomationElement_Release(root);
    if (edit) {
        BOOL hidden = TRUE;
        if (FAILED(IUIAutomationElement_get_CurrentIsPassword(edit, &hidden)) || hidden) {
            IUIAutomationElement_Release(edit);
            return NULL;
        }
    }
    return edit;
}

static IUIAutomationElement *cage_input_bridge(IUIAutomation *automation, HWND window) {
    if (!cage_window(window)) return NULL;
    IUIAutomationElement *root = NULL, *bridge = NULL;
    IUIAutomationCondition *chinese = NULL, *english = NULL, *names = NULL;
    VARIANT name = {.vt = VT_BSTR};
    if (SUCCEEDED(IUIAutomation_ElementFromHandle(automation, window, &root)) && root) {
        name.bstrVal = SysAllocString(L"Cage 网页输入");
        IUIAutomation_CreatePropertyCondition(automation, UIA_NamePropertyId, name, &chinese);
        SysFreeString(name.bstrVal);
        name.bstrVal = SysAllocString(L"Cage web input");
        IUIAutomation_CreatePropertyCondition(automation, UIA_NamePropertyId, name, &english);
        SysFreeString(name.bstrVal);
        if (chinese && english &&
            SUCCEEDED(IUIAutomation_CreateOrCondition(automation, chinese, english, &names))) {
            IUIAutomationElement_FindFirst(root, TreeScope_Descendants, names, &bridge);
        }
    }
    if (names) IUIAutomationCondition_Release(names);
    if (english) IUIAutomationCondition_Release(english);
    if (chinese) IUIAutomationCondition_Release(chinese);
    if (root) IUIAutomationElement_Release(root);
    return bridge;
}

static bool is_feishu_editor(IUIAutomationElement *element) {
    BSTR cls = NULL;
    bool matches = SUCCEEDED(IUIAutomationElement_get_CurrentClassName(element, &cls)) &&
                   cls && wcsstr(cls, L"editor-kit-container") && wcsstr(cls, L"innerdocbody");
    SysFreeString(cls);
    return matches;
}

bool editor_capture(InputTarget target, RewriteGesture gesture, EditorSnapshot *snapshot,
                    wchar_t **source) {
    *snapshot = (EditorSnapshot){0};
    *source = NULL;
    if (!input_target_is_current(target)) return false;
    snapshot->target = target;
    if (native_edit_kind(target.focus)) {
        if (GetWindowLongPtrW(target.focus, GWL_STYLE) & (ES_PASSWORD | ES_READONLY)) return false;
        snapshot->original = read_edit(target.focus);
    } else {
        snapshot->com_initialized = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
        if (snapshot->com_initialized) snapshot->automation = make_automation();
        bool password = false;
        if (snapshot->automation) snapshot->element = focused_element(snapshot->automation, &password);
        bool terminal = terminal_window(target.window) || terminal_window(target.focus);
        CONTROLTYPEID type = 0;
        if (snapshot->element) IUIAutomationElement_get_CurrentControlType((IUIAutomationElement *)snapshot->element, &type);
        if (password) goto failed;
        if (snapshot->automation) {
            IUIAutomationElement *bridge = cage_input_bridge(snapshot->automation, target.window);
            if (bridge) {
                BOOL active = FALSE;
                IUIAutomationElement_get_CurrentHasKeyboardFocus(bridge, &active);
                if (active || type == UIA_DocumentControlTypeId || !snapshot->element) {
                    if (snapshot->element) IUIAutomationElement_Release((IUIAutomationElement *)snapshot->element);
                    snapshot->element = bridge;
                    snapshot->cage_draft = true;
                    snapshot->shortcut_editor = true;
                } else {
                    IUIAutomationElement_Release(bridge);
                }
            }
        }
        if (snapshot->cage_draft) {
            // The accessible textarea relays keys to the guest. Its value is not the guest draft.
            snapshot->original = copy_target_text(target, 'C', COPY_EDITOR, NULL, CAGE_CLIPBOARD_MS);
            snapshot->copied_draft = true;
        } else {
            if (snapshot->automation && (!snapshot->element || type == UIA_DocumentControlTypeId || type == UIA_PaneControlTypeId)) {
                IUIAutomationElement *edit = editor_under_caret_or_click(snapshot->automation, target);
                if (edit) {
                    if (snapshot->element) IUIAutomationElement_Release((IUIAutomationElement *)snapshot->element);
                    snapshot->element = edit;
                    snapshot->hit_tested = true;
                    type = UIA_EditControlTypeId;
                }
            }
            if (terminal && type != UIA_EditControlTypeId) goto failed;
            if (snapshot->element) {
                snapshot->original = read_element_text(snapshot->element);
                snapshot->shortcut_editor = is_shortcut_editor(snapshot->element);
                snapshot->feishu_draft = is_feishu_editor(snapshot->element);
                if (snapshot->shortcut_editor) snapshot->hit_tested = false;
            }
            if (snapshot->hit_tested) {
                // Embedded editors can report their host document as focused. Match the actual keyboard selection.
                if (!snapshot->original || !input_target_is_current(target)) goto failed;
                wchar_t *copy = copy_target_text(target, 'C', COPY_EDITOR, snapshot->original, CLIPBOARD_COPY_MS);
                bool matches = copy && same_editor_text(copy, snapshot->original);
                free(copy);
                if (!matches) goto failed;
            }
            if (!snapshot->original && !snapshot->shortcut_editor && !terminal &&
                (!snapshot->element || type == UIA_CustomControlTypeId || type == UIA_PaneControlTypeId) &&
                has_keyboard_editor_caret(target.focus)) snapshot->shortcut_editor = true;
        }
    }
    if (snapshot->original) *source = gt_wcsdup(snapshot->original);
    bool captured = has_rewrite_source(*source, gesture, snapshot);
    if (!captured && !snapshot->copied_draft && snapshot->shortcut_editor && input_target_is_current(target)) {
        free(*source);
        free(snapshot->original);
        snapshot->original = copy_target_text(target, 'C', COPY_EDITOR, NULL, CLIPBOARD_COPY_MS);
        snapshot->copied_draft = true;
        *source = snapshot->original ? gt_wcsdup(snapshot->original) : NULL;
        captured = has_rewrite_source(*source, gesture, snapshot);
    }
    if (captured && input_target_is_current(target)) return true;
failed:
    free(*source);
    *source = NULL;
    editor_snapshot_free(snapshot);
    return false;
}

static bool edit_char_position(HWND edit, size_t index, POINT *pt) {
    DWORD_PTR packed;
    if (!edit_message(edit, EM_POSFROMCHAR, index, 0, &packed) || (LONG)packed == -1) return false;
    *pt = (POINT){(short)LOWORD(packed), (short)HIWORD(packed)};
    return true;
}

static bool native_progress_anchor(HWND edit, const wchar_t *text, size_t first, size_t end, POINT *pt) {
    POINT next;
    RECT client;
    if (!edit_char_position(edit, first, pt) || !GetClientRect(edit, &client) || !PtInRect(&client, *pt))
        return false;
    DWORD_PTR font = 0;
    edit_message(edit, WM_GETFONT, 0, 0, &font);
    HDC dc = GetDC(edit);
    if (!dc) return false;
    HGDIOBJ previous = font ? SelectObject(dc, (HFONT)font) : NULL;
    SIZE glyph = {0}, spaces = {0};
    bool measured = GetTextExtentPoint32W(dc, text + first, (int)(end - first), &glyph) &&
                    GetTextExtentPoint32W(dc, L"   ", 3, &spaces);
    if (previous) SelectObject(dc, previous);
    ReleaseDC(edit, dc);
    if (!measured) return false;

    // A trailing space can soft-wrap. Keep the indicator on the last glyph's line.
    pt->x = edit_char_position(edit, end, &next) && next.y == pt->y ? next.x : pt->x + glyph.cx;
    pt->x += spaces.cx;
    pt->y += glyph.cy / 2;
    return ClientToScreen(edit, pt) != 0;
}

static bool text_line_rect(IUIAutomationTextRange *range, RECT *rect) {
    SAFEARRAY *array = NULL;
    if (FAILED(IUIAutomationTextRange_GetBoundingRectangles(range, &array)) || !array) return false;
    double *r = NULL;
    bool valid = false;
    if (SafeArrayGetDim(array) == 1 && SUCCEEDED(SafeArrayAccessData(array, (void **)&r))) {
        for (ULONG i = 0; i + 3 < array->rgsabound[0].cElements; i += 4) {
            RECT run = {lround(r[i]), lround(r[i + 1]),
                        lround(r[i] + r[i + 2]), lround(r[i + 1] + r[i + 3])};
            if (IsRectEmpty(&run)) continue;
            if (valid && (run.top >= rect->bottom || run.bottom <= rect->top)) {
                valid = false;
                break;
            }
            if (valid) UnionRect(rect, rect, &run);
            else *rect = run;
            valid = true;
        }
        SafeArrayUnaccessData(array);
    }
    SafeArrayDestroy(array);
    return valid;
}

static int three_space_width(IUIAutomationTextRange *range, POINT point) {
    VARIANT face, size;
    VariantInit(&face);
    VariantInit(&size);
    IUIAutomationTextRange_GetAttributeValue(range, UIA_FontNameAttributeId, &face);
    IUIAutomationTextRange_GetAttributeValue(range, UIA_FontSizeAttributeId, &size);
    int width = 0;
    if (face.vt == VT_BSTR && size.vt == VT_R8 && size.dblVal > 0) {
        int height = (int)lround(size.dblVal * get_dpi_for_point(point) / 72.0);
        HFONT font = CreateFontW(-height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 0, 0, 0, 0, face.bstrVal);
        HDC dc = GetDC(NULL);
        if (dc && font) {
            HGDIOBJ previous = SelectObject(dc, font);
            SIZE extent;
            if (GetTextExtentPoint32W(dc, L"   ", 3, &extent)) width = extent.cx;
            SelectObject(dc, previous);
        }
        if (dc) ReleaseDC(NULL, dc);
        if (font) DeleteObject(font);
    }
    VariantClear(&size);
    VariantClear(&face);
    return width;
}

static bool automation_progress_anchor(IUIAutomationElement *element, const wchar_t *text,
                                       size_t first, size_t end, POINT *pt) {
    IUIAutomationTextRange *doc = editor_text_range(element), *last = NULL;
    if (!doc) return false;
    BSTR glyph = SysAllocStringLen(text + first, (UINT)(end - first));
    RECT rect = {0}, span;
    bool found = false;
    // A cold Chromium accessibility tree returns empty rectangles until its renderer publishes inline bounds.
    ULONGLONG deadline = GetTickCount64() + 125;
    while (glyph && SUCCEEDED(IUIAutomationTextRange_FindText(doc, glyph, TRUE, FALSE, &last)) && last) {
        found = text_line_rect(last, &rect);
        if (found || GetTickCount64() >= deadline) break;
        IUIAutomationTextRange_Release(last);
        last = NULL;
        Sleep(16);
    }
    SysFreeString(glyph);
    IUIAutomationTextRange_Release(doc);
    if (!last) return false;

    if (found) {
        *pt = (POINT){rect.right, (rect.top + rect.bottom) / 2};
        int moved = 0;
        if (wcsspn(text + end, L" \u00a0\u3000") >= 3 &&
            SUCCEEDED(IUIAutomationTextRange_MoveEndpointByUnit(last, TextPatternRangeEndpoint_End,
                       TextUnit_Character, 3, &moved)) && moved == 3 && text_line_rect(last, &span) &&
            span.top == rect.top && span.bottom == rect.bottom && span.right > rect.right) {
            pt->x = span.right;
        } else {
            int spaces = three_space_width(last, *pt);
            pt->x += spaces;
            found = spaces > 0;
        }
    }
    IUIAutomationTextRange_Release(last);
    return found;
}

bool editor_progress_anchor(const EditorSnapshot *snapshot, POINT *anchor) {
    if (snapshot->cage_draft) {
        RECT caret;
        if (FAILED(IUIAutomationElement_get_CurrentBoundingRectangle((IUIAutomationElement *)snapshot->element, &caret)) ||
            IsRectEmpty(&caret)) return false;
        *anchor = (POINT){caret.left, (caret.top + caret.bottom) / 2};
        return true;
    }
    const wchar_t *text = snapshot->original;
    size_t end = wcslen(text);
    while (end && wcschr(editor_tail, text[end - 1])) end--;
    if (!end) return false;
    size_t first = end - 1;
    if (first && IS_LOW_SURROGATE(text[first]) && IS_HIGH_SURROGATE(text[first - 1])) first--;
    if (snapshot->element) return automation_progress_anchor(snapshot->element, text, first, end, anchor);

    if (snapshot->copied_draft) return false;
    if (native_edit_kind(snapshot->target.focus) == 1)
        return native_progress_anchor(snapshot->target.focus, text, first, end, anchor);
    // RichEdit's EM_POSFROMCHAR takes a process-local pointer. Its UIA range works across processes.
    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) return false;
    IUIAutomation *automation = make_automation();
    IUIAutomationElement *element = NULL;
    bool found = automation && SUCCEEDED(IUIAutomation_ElementFromHandle(automation, snapshot->target.focus, &element)) &&
                 element && automation_progress_anchor(element, text, first, end, anchor);
    if (element) IUIAutomationElement_Release(element);
    if (automation) IUIAutomation_Release(automation);
    CoUninitialize();
    return found;
}

static bool replace_native_editor(const EditorSnapshot *snapshot, const wchar_t *text) {
    InputTarget target = snapshot->target;
    LONG_PTR style = GetWindowLongPtrW(target.focus, GWL_STYLE);
    DWORD_PTR limit;
    if ((style & (ES_PASSWORD | ES_READONLY)) ||
        (!(style & ES_MULTILINE) && wcspbrk(text, L"\r\n")) ||
        !edit_message(target.focus, EM_GETLIMITTEXT, 0, 0, &limit) ||
        (limit && wcslen(text) > limit)) return false;
    wchar_t *current = read_edit(target.focus);
    bool same = current && wcscmp(current, snapshot->original) == 0;
    free(current);
    DWORD_PTR result;
    if (!same || !input_target_is_current(target) ||
        !edit_message(target.focus, EM_SETSEL, 0, -1, &result) ||
        !input_target_is_current(target) ||
        !edit_message(target.focus, EM_REPLACESEL, TRUE, (LPARAM)text, &result)) return false;

    DWORD_PTR end;
    if (edit_message(target.focus, WM_GETTEXTLENGTH, 0, 0, &end) &&
        input_target_is_current(target) &&
        edit_message(target.focus, EM_SETSEL, end, (LPARAM)end, &result)) {
        edit_message(target.focus, EM_SCROLLCARET, 0, 0, &result);
    }
    return true;
}

static bool automation_editor_is_focused(IUIAutomationElement *element, InputTarget target) {
    BOOL focused = FALSE;
    return SUCCEEDED(IUIAutomationElement_get_CurrentHasKeyboardFocus(element, &focused)) &&
           focused && input_target_is_current(target);
}

static bool move_automation_caret_to_end(IUIAutomationElement *element, InputTarget target) {
    IUIAutomationTextRange *range = editor_text_range(element);
    if (!range) return false;
    bool moved = SUCCEEDED(IUIAutomationTextRange_MoveEndpointByRange(
                     range, TextPatternRangeEndpoint_Start, range, TextPatternRangeEndpoint_End)) &&
                 automation_editor_is_focused(element, target) &&
                 SUCCEEDED(IUIAutomationTextRange_Select(range));
    if (moved) IUIAutomationTextRange_ScrollIntoView(range, FALSE);
    IUIAutomationTextRange_Release(range);
    return moved;
}

static bool replace_automation_editor(IUIAutomationElement *element, InputTarget target,
                                      const wchar_t *original, const wchar_t *text) {
    IUIAutomationValuePattern *value = editable_value(element);
    if (!value) return false;

    BSTR current = NULL;
    BSTR replacement = SysAllocString(text);
    bool replaced = replacement &&
                    SUCCEEDED(IUIAutomationValuePattern_get_CurrentValue(value, &current)) && current &&
                    wcscmp(current, original) == 0 && input_target_is_current(target) &&
                    SUCCEEDED(IUIAutomationValuePattern_SetValue(value, replacement));
    SysFreeString(current);
    SysFreeString(replacement);

    if (replaced) {
        // Chromium dispatches SetValue to its renderer. Rich editors can report success without changing the value.
        replaced = false;
        for (int attempt = 0; attempt < 4 && input_target_is_current(target); attempt++) {
            current = NULL;
            if (SUCCEEDED(IUIAutomationValuePattern_get_CurrentValue(value, &current)) && current) {
                replaced = wcscmp(current, text) == 0;
            }
            SysFreeString(current);
            if (replaced) break;
            if (attempt < 3) Sleep(12);
        }
        if (replaced && !move_automation_caret_to_end(element, target) &&
            automation_editor_is_focused(element, target)) {
            send_control_shortcut(VK_END);
        }
    }
    IUIAutomationValuePattern_Release(value);
    return replaced;
}

static wchar_t comparable_editor_char(const wchar_t **text) {
    wchar_t ch = **text;
    if (ch) (*text)++;
    if (ch == L'\r' && **text == L'\n') {
        (*text)++;
        return L'\n';
    }
    return ch == 0x00A0 ? L' ' : ch;
}

static bool same_editor_text(const wchar_t *a, const wchar_t *b) {
    a += wcsspn(a, editor_fillers);
    b += wcsspn(b, editor_fillers);
    wchar_t left, right;
    do {
        left = comparable_editor_char(&a);
        right = comparable_editor_char(&b);
        if (left != right) {
            if ((!left || wcschr(editor_fillers, left)) && (!right || wcschr(editor_fillers, right)) &&
                !a[wcsspn(a, editor_fillers)] && !b[wcsspn(b, editor_fillers)]) return true;
            // TextPattern can include a final line break that Ctrl+C omits.
            return (left == L'\n' && !*a && !right) || (right == L'\n' && !*b && !left);
        }
    } while (left);
    return true;
}

static bool editor_has_text(IUIAutomationElement *element, const wchar_t *expected) {
    wchar_t *actual = read_element_text(element);
    bool matches = actual && same_editor_text(actual, expected);
    free(actual);
    return matches;
}

static bool verify_editor_text(IUIAutomationElement *element, InputTarget target,
                               const wchar_t *expected) {
    ULONGLONG deadline = GetTickCount64() + REWRITE_UPDATE_MS;
    while (input_target_is_current(target)) {
        if (editor_has_text(element, expected)) return true;
        IUIAutomationTextRange *document = editor_text_range(element);
        if (document) {
            BSTR text = NULL;
            IUIAutomationTextRange_GetText(document, MAX_EDITOR_TEXT + 1, &text);
            bool matches = text && same_editor_text(text, expected);
            SysFreeString(text);
            IUIAutomationTextRange_Release(document);
            if (matches) return true;
        }
        if (GetTickCount64() >= deadline) break;
        Sleep(15);
    }
    return false;
}

static bool whole_document_is_selected(IUIAutomationTextPattern *pattern,
                                       IUIAutomationTextRange *document, InputTarget target,
                                       const wchar_t *original) {
    // Web editors apply selection on the renderer thread.
    ULONGLONG deadline = GetTickCount64() + REWRITE_UPDATE_MS;
    while (input_target_is_current(target)) {
        IUIAutomationTextRange *selection = single_selected_range(pattern, NULL);
        if (selection) {
            BOOL same = FALSE;
            IUIAutomationTextRange_Compare(document, selection, &same);
            if (!same) {
                // Chromium can represent the very same selection with an endpoint in an adjacent text node.
                BSTR text = NULL;
                same = SUCCEEDED(IUIAutomationTextRange_GetText(selection, MAX_EDITOR_TEXT + 1, &text)) &&
                       text && same_editor_text(text, original);
                SysFreeString(text);
            }
            IUIAutomationTextRange_Release(selection);
            if (same) return true;
        }
        if (GetTickCount64() >= deadline) break;
        Sleep(15);
    }
    return false;
}

static bool select_draft_by_keyboard(const EditorSnapshot *snapshot, IUIAutomationElement *element) {
    IUIAutomation *automation = snapshot->automation;
    IUIAutomationTreeWalker *walker = NULL;
    if (!automation || FAILED(IUIAutomation_get_ControlViewWalker(automation, &walker)) || !walker) return false;
    IUIAutomationElement *parent = NULL;
    IUIAutomationTreeWalker_GetParentElement(walker, element, &parent);
    while (parent) {
        CONTROLTYPEID type = 0;
        IUIAutomationElement_get_CurrentControlType(parent, &type);
        if (type == UIA_DocumentControlTypeId) break;
        IUIAutomationElement *next = NULL;
        IUIAutomationTreeWalker_GetParentElement(walker, parent, &next);
        IUIAutomationElement_Release(parent);
        parent = next;
    }
    IUIAutomationTreeWalker_Release(walker);
    bool selected = false;
    if (input_target_is_current(snapshot->target) && send_control_shortcut('A')) {
        ULONGLONG deadline = GetTickCount64() + REWRITE_UPDATE_MS;
        while (input_target_is_current(snapshot->target)) {
            wchar_t *text = read_accessible_selection(element, NULL, NULL);
            // In QQ, the field exposes its value while the enclosing document can own the selection.
            if (!text && parent) text = read_accessible_selection(parent, NULL, NULL);
            selected = text && same_editor_text(text, snapshot->original);
            free(text);
            if (selected || GetTickCount64() >= deadline) break;
            Sleep(15);
        }
    }
    if (parent) IUIAutomationElement_Release(parent);
    return selected;
}

static bool select_verified_draft(IUIAutomationElement *element, const EditorSnapshot *snapshot) {
    InputTarget target = snapshot->target;
    const wchar_t *original = snapshot->original;
    if (!editor_has_text(element, original) || !automation_editor_is_focused(element, target)) return false;
    IUIAutomationTextPattern *pattern = editor_text_pattern(element);
    if (!pattern) return select_draft_by_keyboard(snapshot, element);

    IUIAutomationTextRange *document = NULL;
    IUIAutomationTextPattern_get_DocumentRange(pattern, &document);
    BSTR document_text = NULL;
    bool same_document = document &&
        SUCCEEDED(IUIAutomationTextRange_GetText(document, MAX_EDITOR_TEXT + 1, &document_text)) &&
        document_text && same_editor_text(document_text, original);
    SysFreeString(document_text);
    bool whole_draft_selected = false;
    if (same_document && input_target_is_current(target) && SUCCEEDED(IUIAutomationTextRange_Select(document))) {
        whole_draft_selected = whole_document_is_selected(pattern, document, target, original);
    }
    if (document) IUIAutomationTextRange_Release(document);
    IUIAutomationTextPattern_Release(pattern);
    if (!whole_draft_selected && automation_editor_is_focused(element, target) && editor_has_text(element, original))
        whole_draft_selected = select_draft_by_keyboard(snapshot, element);
    return whole_draft_selected && automation_editor_is_focused(element, target);
}

static bool automation_draft_is_empty(IUIAutomationElement *element) {
    IUIAutomationTextRange *document = editor_text_range(element);
    if (!document) return false;
    BSTR text = NULL;
    bool empty = SUCCEEDED(IUIAutomationTextRange_GetText(document, MAX_EDITOR_TEXT + 1, &text)) &&
                 (!text || !text[wcsspn(text, editor_tail)]);
    SysFreeString(text);
    IUIAutomationTextRange_Release(document);
    return empty;
}

static void restore_empty_feishu_draft(IUIAutomationElement *element, const EditorSnapshot *snapshot) {
    InputTarget target = snapshot->target;
    if (!automation_editor_is_focused(element, target) || !automation_draft_is_empty(element) ||
        !input_target_is_current(target)) return;

    // An empty paste is itself undoable in the Feishu composer.
    if (send_control_shortcut('Z') && verify_editor_text(element, target, snapshot->original)) return;
    if (automation_editor_is_focused(element, target) && automation_draft_is_empty(element) &&
        input_target_is_current(target)) {
        paste_editor_text(target, snapshot->original, true);
    }
}

static bool replace_with_shortcuts(IUIAutomationElement *element, const EditorSnapshot *snapshot,
                                   const wchar_t *text) {
    InputTarget target = snapshot->target;
    bool use_window_focus = snapshot->cage_draft || snapshot->hit_tested;
    if (!(use_window_focus || (element ? automation_editor_is_focused(element, target) : has_keyboard_editor_caret(target.focus))) ||
        !input_target_is_current(target)) return false;
    DWORD timeout = snapshot->cage_draft ? CAGE_CLIPBOARD_MS : CLIPBOARD_COPY_MS;
    bool selected_by_copy = use_window_focus || snapshot->feishu_draft || snapshot->copied_draft || !element ||
                            !select_verified_draft(element, snapshot);
    if (selected_by_copy) {
        if (!input_target_is_current(target)) return false;
        wchar_t *current = copy_target_text(target, 'C', COPY_EDITOR_FOR_PASTE, snapshot->original, timeout);
        if (!current) return false;
        bool already_applied = same_editor_text(current, text);
        bool unchanged = same_editor_text(current, snapshot->original);
        free(current);
        if (already_applied || !unchanged) {
            collapse_selection(target);
            return already_applied;
        }
    }

    if (!input_target_is_current(target) || (element && !use_window_focus && !automation_editor_is_focused(element, target))) return false;
    if (!selected_by_copy && type_editor_text(text)) {
        if (verify_editor_text(element, target, text)) return true;
        // Some controls ignore Unicode input. Only try pasting if the original draft is still intact.
        if (!select_verified_draft(element, snapshot)) return false;
    }
    if (paste_editor_text(target, text, snapshot->cage_draft || snapshot->feishu_draft)) {
        // The guest clipboard already contains the pasted value, so copying it again can yield no update.
        if (snapshot->cage_draft) return true;
        if (element && (!snapshot->copied_draft || snapshot->feishu_draft) &&
            verify_editor_text(element, target, text)) return true;
        if (!input_target_is_current(target) || (element && !use_window_focus && !automation_editor_is_focused(element, target))) return false;
        wchar_t *actual = copy_target_text(target, 'C', COPY_EDITOR, text, timeout);
        bool replaced = actual && same_editor_text(actual, text);
        free(actual);
        if (replaced) return true;
    }
    collapse_selection(target);
    if (snapshot->feishu_draft) restore_empty_feishu_draft(element, snapshot);
    return false;
}

static void reconcile_delayed_spaces(EditorSnapshot *snapshot) {
    if (!snapshot->element) return;
    wchar_t *current = read_element_text(snapshot->element);
    if (!current) return;
    size_t old_spaces, new_spaces;
    size_t old_end = before_trigger_spaces(snapshot->original, &old_spaces);
    size_t new_end = before_trigger_spaces(current, &new_spaces);
    // QQ's accessibility value may publish the three shortcut spaces after the model request has started.
    if (old_end == new_end && new_spaces > old_spaces && new_spaces - old_spaces <= 3 &&
        wcsncmp(snapshot->original, current, old_end) == 0) {
        free(snapshot->original);
        snapshot->original = current;
    } else {
        free(current);
    }
}

bool editor_replace(EditorSnapshot *snapshot, const wchar_t *text) {
    InputTarget target = snapshot->target;
    if (!input_target_is_current(target)) return false;
    if (snapshot->cage_draft || snapshot->feishu_draft)
        return replace_with_shortcuts(snapshot->element, snapshot, text);
    reconcile_delayed_spaces(snapshot);
    if (!snapshot->element) return snapshot->copied_draft ? replace_with_shortcuts(NULL, snapshot, text)
                                                         : replace_native_editor(snapshot, text);

    IUIAutomation *automation = snapshot->automation;
    if (!snapshot->hit_tested && automation_editor_is_focused(snapshot->element, target)) {
        if (replace_automation_editor(snapshot->element, target, snapshot->original, text)) return true;
        return snapshot->shortcut_editor && replace_with_shortcuts(snapshot->element, snapshot, text);
    }
    bool password = false;
    IUIAutomationElement *focused = focused_element(automation, &password);
    if (!focused) return false;
    if (snapshot->hit_tested) {
        CONTROLTYPEID type = 0;
        IUIAutomationElement_get_CurrentControlType(focused, &type);
        BOOL same = FALSE;
        IUIAutomation_CompareElements(automation, snapshot->element, focused, &same);
        IUIAutomationElement_Release(focused);
        if (!same && type != UIA_DocumentControlTypeId && type != UIA_PaneControlTypeId) return false;
        return replace_with_shortcuts(snapshot->element, snapshot, text);
    }
    BOOL same_element = FALSE;
    IUIAutomation_CompareElements(automation, snapshot->element, focused, &same_element);
    bool replaced = same_element && replace_automation_editor(focused, target, snapshot->original, text);
    if (same_element && !replaced && snapshot->shortcut_editor) {
        replaced = replace_with_shortcuts(focused, snapshot, text);
    }
    IUIAutomationElement_Release(focused);
    return replaced;
}

void editor_snapshot_free(EditorSnapshot *snapshot) {
    IUIAutomationElement *element = snapshot->element;
    IUIAutomation *automation = snapshot->automation;
    if (element) IUIAutomationElement_Release(element);
    if (automation) IUIAutomation_Release(automation);
    if (snapshot->com_initialized) CoUninitialize();
    free(snapshot->original);
    *snapshot = (EditorSnapshot){0};
}

typedef struct {
    UINT format;
    HANDLE data;
} ClipboardFormat;

static UINT handle_format(UINT format) {
    switch (format) {
        case CF_DSPBITMAP: return CF_BITMAP;
        case CF_DSPENHMETAFILE: return CF_ENHMETAFILE;
        case CF_DSPMETAFILEPICT: return CF_METAFILEPICT;
        default: return format;
    }
}

static void free_clipboard_data(const ClipboardFormat *entry) {
    if (!entry->data) return;
    switch (handle_format(entry->format)) {
        case CF_BITMAP:
        case CF_PALETTE:
            DeleteObject(entry->data);
            break;
        case CF_ENHMETAFILE:
            DeleteEnhMetaFile(entry->data);
            break;
        case CF_METAFILEPICT: {
            METAFILEPICT *picture = GlobalLock(entry->data);
            if (picture) {
                DeleteMetaFile(picture->hMF);
                GlobalUnlock(entry->data);
            }
            GlobalFree(entry->data);
            break;
        }
        default:
            GlobalFree(entry->data);
            break;
    }
}

static HANDLE duplicate_clipboard_data(UINT format, SIZE_T *budget) {
    if (format == CF_OWNERDISPLAY ||
        (format >= CF_PRIVATEFIRST && format <= CF_PRIVATELAST) ||
        (format >= CF_GDIOBJFIRST && format <= CF_GDIOBJLAST)) return NULL;
    HANDLE data = GetClipboardData(format);
    if (!data) return NULL;

    SIZE_T size;
    UINT kind = handle_format(format);
    switch (kind) {
        case CF_BITMAP: {
            BITMAP bitmap;
            if (!GetObjectW(data, sizeof(bitmap), &bitmap)) return NULL;
            size = (SIZE_T)bitmap.bmWidthBytes * bitmap.bmHeight * bitmap.bmPlanes;
            break;
        }
        case CF_PALETTE:
            size = 256 * sizeof(PALETTEENTRY);
            break;
        case CF_ENHMETAFILE:
            size = GetEnhMetaFileBits(data, 0, NULL);
            break;
        case CF_METAFILEPICT: {
            METAFILEPICT *picture = GlobalLock(data);
            if (!picture) return NULL;
            size = GetMetaFileBitsEx(picture->hMF, 0, NULL);
            GlobalUnlock(data);
            break;
        }
        default:
            size = GlobalSize(data);
            break;
    }
    if (!size || size > *budget) return NULL;
    *budget -= size;
    if (kind == CF_ENHMETAFILE) return CopyEnhMetaFileW(data, NULL);
    return OleDuplicateData(data, (CLIPFORMAT)kind, 0);
}

static bool save_open_clipboard(ClipboardFormat *formats, int count) {
    SIZE_T budget = MAX_CLIPBOARD_BYTES;
    UINT format = 0;
    for (int i = 0; i < count; i++) {
        format = EnumClipboardFormats(format);
        if (!format) return false;
        formats[i].format = format;
        formats[i].data = duplicate_clipboard_data(format, &budget);
        if (!formats[i].data) return false;
    }
    SetLastError(ERROR_SUCCESS);
    return !EnumClipboardFormats(format) && GetLastError() == ERROR_SUCCESS;
}

static bool restore_open_clipboard(ClipboardFormat *formats, int count) {
    if (!EmptyClipboard()) return false;
    bool ok = true;
    for (int i = 0; i < count; i++) {
        if (SetClipboardData(formats[i].format, formats[i].data)) formats[i].data = NULL;
        else ok = false;
    }
    return ok;
}

static wchar_t *read_open_clipboard(void) {
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (!data) return NULL;
    SIZE_T capacity = GlobalSize(data) / sizeof(wchar_t);
    const wchar_t *text = GlobalLock(data);
    if (!text) return NULL;
    SIZE_T length = wcsnlen(text, min(capacity, MAX_EDITOR_TEXT + 1u));
    wchar_t *copy = length && length < capacity && length <= MAX_EDITOR_TEXT ? gt_wcsdup(text) : NULL;
    GlobalUnlock(data);
    return copy;
}

static HGLOBAL copy_clipboard_memory(const void *content, SIZE_T bytes) {
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!data) return NULL;
    void *memory = GlobalLock(data);
    if (!memory) {
        GlobalFree(data);
        return NULL;
    }
    memcpy(memory, content, bytes);
    GlobalUnlock(data);
    return data;
}

bool clipboard_set_text(HWND owner, const wchar_t *text) {
    HGLOBAL data = copy_clipboard_memory(text, (wcslen(text) + 1) * sizeof(wchar_t));
    if (!data) return false;
    bool copied = false;
    if (TryAcquireSRWLockExclusive(&g_clipboard_lock)) {
        if (OpenClipboard(owner)) {
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
            CloseClipboard();
        }
        ReleaseSRWLockExclusive(&g_clipboard_lock);
    }
    if (!copied) GlobalFree(data);
    return copied;
}

static INPUT keyboard_event(WORD key, bool released) {
    INPUT event = {0};
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = key;
    event.ki.dwExtraInfo = MAGIC_EXTRA_INFO;
    if (released) event.ki.dwFlags = KEYEVENTF_KEYUP;
    if (key == VK_INSERT || key == VK_END || key == VK_RIGHT) event.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    return event;
}

static bool edit_modifiers_pressed(void) {
    return GetAsyncKeyState(VK_CONTROL) < 0 || GetAsyncKeyState(VK_SHIFT) < 0 ||
           GetAsyncKeyState(VK_MENU) < 0 || GetAsyncKeyState(VK_LWIN) < 0 ||
           GetAsyncKeyState(VK_RWIN) < 0;
}

static UINT type_editor_text(const wchar_t *text) {
    size_t length = wcslen(text);
    if (!length || length > MAX_TYPED_REWRITE || edit_modifiers_pressed()) return 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] < L' ' || text[i] == 0x7F || text[i] == 0x2028 || text[i] == 0x2029) return 0;
    }
    UINT count = (UINT)(length * 2);
    INPUT *events = malloc(count * sizeof(*events));
    if (!events) return 0;
    for (size_t i = 0; i < length; i++) {
        INPUT input = {0};
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = (WORD)text[i];
        input.ki.dwFlags = KEYEVENTF_UNICODE;
        input.ki.dwExtraInfo = MAGIC_EXTRA_INFO;
        events[i * 2] = input;
        input.ki.dwFlags |= KEYEVENTF_KEYUP;
        events[i * 2 + 1] = input;
    }
    UINT sent = SendInput(count, events, sizeof(*events));
    free(events);
    return sent;
}

static bool send_edit_shortcut(WORD key, bool select_all) {
    if (edit_modifiers_pressed()) return false;
    INPUT events[6];
    UINT count = 0;
    events[count++] = keyboard_event(VK_LCONTROL, false);
    if (select_all) {
        events[count++] = keyboard_event('A', false);
        events[count++] = keyboard_event('A', true);
    }
    events[count++] = keyboard_event(key, false);
    events[count++] = keyboard_event(key, true);
    events[count++] = keyboard_event(VK_LCONTROL, true);
    return SendInput(count, events, sizeof(INPUT)) == count;
}

static bool send_control_shortcut(WORD key) {
    return send_edit_shortcut(key, false);
}

static void collapse_selection(InputTarget target) {
    if (!input_target_is_current(target)) return;
    INPUT events[] = {keyboard_event(VK_RIGHT, false), keyboard_event(VK_RIGHT, true)};
    SendInput(ARRAYSIZE(events), events, sizeof(INPUT));
}

static wchar_t *wait_for_copy(HWND owner, InputTarget target, DWORD previous_sequence,
                              ClipboardFormat *formats, int count, const wchar_t *expected, DWORD timeout) {
    DWORD focus_pid = 0, window_pid = 0;
    GetWindowThreadProcessId(target.focus, &focus_pid);
    GetWindowThreadProcessId(target.window, &window_pid);
    ULONGLONG deadline = GetTickCount64() + timeout;
    for (;;) {
        DWORD sequence = GetClipboardSequenceNumber();
        if (sequence != previous_sequence && OpenClipboard(owner)) {
            DWORD owner_pid = 0;
            GetWindowThreadProcessId(GetClipboardOwner(), &owner_pid);
            wchar_t *text = NULL;
            bool target_owner = owner_pid && (owner_pid == focus_pid || owner_pid == window_pid);
            if ((target_owner || expected) &&
                GetClipboardSequenceNumber() == sequence &&
                input_target_is_current(target)) {
                text = read_open_clipboard();
                // A broker process may own the copy. Only accept it if it exactly matches the captured field.
                if ((!target_owner && (!text || !same_editor_text(text, expected))) ||
                    !restore_open_clipboard(formats, count)) {
                    free(text);
                    text = NULL;
                }
            }
            CloseClipboard();
            return text;
        }

        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return NULL;
        DWORD wait = (DWORD)(deadline - now);
        if (sequence != previous_sequence && wait > 5) wait = 5;
        MsgWaitForMultipleObjectsEx(0, NULL, wait, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
        MSG message;
        while (PeekMessageW(&message, owner, WM_CLIPBOARDUPDATE, WM_CLIPBOARDUPDATE, PM_REMOVE)) {}
    }
}

static void free_clipboard_formats(ClipboardFormat *formats, int count) {
    if (!formats) return;
    for (int i = 0; i < count; i++) free_clipboard_data(&formats[i]);
    free(formats);
}

static bool open_clipboard_for_edit(HWND owner) {
    for (int attempt = 0; attempt < 4; attempt++) {
        if (OpenClipboard(owner)) return true;
        if (attempt < 3) Sleep(5);
    }
    return false;
}

static wchar_t *copy_target_text(InputTarget target, WORD key, CopyMode mode, const wchar_t *expected,
                                 DWORD timeout) {
    AcquireSRWLockExclusive(&g_clipboard_lock);
    HWND owner = CreateWindowExW(0, L"Static", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    wchar_t *text = NULL;
    if (owner && AddClipboardFormatListener(owner) && open_clipboard_for_edit(owner)) {
        int count = CountClipboardFormats();
        ClipboardFormat *formats = count > 0 ? calloc(count, sizeof(*formats)) : NULL;
        bool saved = (count == 0 || formats) && save_open_clipboard(formats, count);
        DWORD sequence = GetClipboardSequenceNumber();
        CloseClipboard();
        if (saved && input_target_is_current(target) && GetClipboardSequenceNumber() == sequence &&
            send_edit_shortcut(key, mode != COPY_SELECTION)) {
            text = wait_for_copy(owner, target, sequence, formats, count, expected, timeout);
            if (mode == COPY_EDITOR || (mode == COPY_EDITOR_FOR_PASTE && !text)) {
                collapse_selection(target);
            }
        }
        free_clipboard_formats(formats, count);
        RemoveClipboardFormatListener(owner);
    }
    if (owner) DestroyWindow(owner);
    ReleaseSRWLockExclusive(&g_clipboard_lock);
    return text;
}

typedef struct {
    HGLOBAL text;
    bool rendered;
    ULONGLONG rendered_at;
} PasteClipboard;

static LRESULT CALLBACK paste_clipboard_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
    } else if (msg == WM_RENDERFORMAT && wp == CF_UNICODETEXT) {
        PasteClipboard *payload = (PasteClipboard *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (payload->text && SetClipboardData(CF_UNICODETEXT, payload->text)) {
            payload->text = NULL;
            payload->rendered = true;
            payload->rendered_at = GetTickCount64();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND create_paste_owner(PasteClipboard *payload) {
    static ATOM window_class;
    HINSTANCE instance = GetModuleHandleW(NULL);
    if (!window_class) {
        WNDCLASSW cls = {0};
        cls.lpfnWndProc = paste_clipboard_proc;
        cls.hInstance = instance;
        cls.lpszClassName = L"WWRewritePaste";
        window_class = RegisterClassW(&cls);
    }
    return window_class ? CreateWindowExW(0, MAKEINTATOM(window_class), NULL, 0,
        0, 0, 0, 0, HWND_MESSAGE, NULL, instance, payload) : NULL;
}

static bool set_paste_clipboard(void) {
    UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    DWORD marker = 0;
    HGLOBAL data = exclude ? copy_clipboard_memory(&marker, sizeof(marker)) : NULL;
    if (!data) return false;
    if (!SetClipboardData(exclude, data)) {
        GlobalFree(data);
        return false;
    }
    SetClipboardData(CF_UNICODETEXT, NULL);
    return IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
}

static void finish_paste(HWND owner, PasteClipboard *payload, bool sent,
                         ClipboardFormat *formats, int count, bool async_reader) {
    ULONGLONG deadline = GetTickCount64() + (async_reader ? CAGE_CLIPBOARD_MS : CLIPBOARD_COPY_MS);
    DWORD settle = async_reader ? ASYNC_PASTE_SETTLE_MS : 0;
    do {
        MSG message;
        PeekMessageW(&message, owner, 0, 0, PM_NOREMOVE);
        if (GetClipboardOwner() != owner) return;
        // Cage and Feishu can probe the clipboard before reading the actual paste text.
        if ((!sent || (payload->rendered && GetTickCount64() - payload->rendered_at >= settle)) &&
            OpenClipboard(owner)) {
            if (GetClipboardOwner() == owner) restore_open_clipboard(formats, count);
            CloseClipboard();
            return;
        }
        // The receiving process holds the clipboard until its paste has read the text.
        MsgWaitForMultipleObjectsEx(0, NULL, 5, QS_SENDMESSAGE, 0);
    } while (GetTickCount64() < deadline);
    if (OpenClipboard(owner)) {
        if (GetClipboardOwner() == owner) restore_open_clipboard(formats, count);
        CloseClipboard();
    }
}

static bool paste_editor_text(InputTarget target, const wchar_t *text, bool async_reader) {
    PasteClipboard payload = {.text = copy_clipboard_memory(text, (wcslen(text) + 1) * sizeof(wchar_t))};
    if (!payload.text) return false;
    AcquireSRWLockExclusive(&g_clipboard_lock);
    HWND owner = create_paste_owner(&payload);
    bool sent = false;
    if (owner && open_clipboard_for_edit(owner)) {
        int count = CountClipboardFormats();
        ClipboardFormat *formats = count > 0 ? calloc(count, sizeof(*formats)) : NULL;
        bool saved = (count == 0 || formats) && save_open_clipboard(formats, count);
        bool owns = saved && input_target_is_current(target) && EmptyClipboard();
        bool ready = owns && set_paste_clipboard();
        CloseClipboard();
        if (ready && GetClipboardOwner() == owner && input_target_is_current(target)) {
            sent = send_control_shortcut('V');
        }
        if (owns) finish_paste(owner, &payload, sent, formats, count, async_reader);
        free_clipboard_formats(formats, count);
    }
    if (owner) DestroyWindow(owner);
    ReleaseSRWLockExclusive(&g_clipboard_lock);
    if (payload.text) GlobalFree(payload.text);
    return sent && payload.rendered;
}

static wchar_t *read_native_selection(HWND focus, bool *empty) {
    DWORD start = 0, end = 0;
    DWORD_PTR result;
    if (!edit_message(focus, EM_GETSEL, (WPARAM)&start, (LPARAM)&end, &result)) return NULL;
    if (start >= end) {
        *empty = start == end;
        return NULL;
    }
    wchar_t *text = read_edit(focus);
    if (text && end <= wcslen(text)) {
        memmove(text, text + start, (end - start) * sizeof(*text));
        text[end - start] = L'\0';
        return text;
    }
    free(text);
    return NULL;
}

static bool range_contains_point(IUIAutomationTextPattern *pattern, IUIAutomationTextRange *range,
                                  POINT point) {
    IUIAutomationTextRange *at_point = NULL;
    if (FAILED(IUIAutomationTextPattern_RangeFromPoint(pattern, point, &at_point)) || !at_point) {
        return false;
    }
    int start, end;
    bool contains = SUCCEEDED(IUIAutomationTextRange_CompareEndpoints(range, TextPatternRangeEndpoint_Start,
                        at_point, TextPatternRangeEndpoint_Start, &start)) && start <= 0 &&
                    SUCCEEDED(IUIAutomationTextRange_CompareEndpoints(range, TextPatternRangeEndpoint_End,
                        at_point, TextPatternRangeEndpoint_Start, &end)) && end >= 0;
    IUIAutomationTextRange_Release(at_point);
    return contains;
}

static wchar_t *read_accessible_selection(IUIAutomationElement *element, const POINT *origin, bool *empty) {
    IUIAutomationTextPattern *pattern = editor_text_pattern(element);
    if (!pattern) return NULL;
    IUIAutomationTextRange *range = single_selected_range(pattern, empty);
    BSTR text = NULL;
    if (range) {
        int span;
        if (SUCCEEDED(IUIAutomationTextRange_CompareEndpoints(range, TextPatternRangeEndpoint_Start,
                range, TextPatternRangeEndpoint_End, &span))) {
            if (empty) *empty = span == 0;
            if (span < 0 && (!origin || range_contains_point(pattern, range, *origin))) {
                IUIAutomationTextRange_GetText(range, MAX_EDITOR_TEXT + 1, &text);
            }
        }
        IUIAutomationTextRange_Release(range);
    }
    IUIAutomationTextPattern_Release(pattern);
    return copy_bstr(text);
}

static wchar_t *read_selection_at_point(IUIAutomation *automation, POINT point) {
    IUIAutomationTreeWalker *walker = NULL;
    if (FAILED(IUIAutomation_get_ControlViewWalker(automation, &walker)) || !walker) return NULL;
    IUIAutomationElement *element = NULL;
    IUIAutomation_ElementFromPoint(automation, point, &element);
    wchar_t *text = NULL;
    for (int depth = 0; element && depth < 8; depth++) {
        BOOL password = TRUE;
        if (SUCCEEDED(IUIAutomationElement_get_CurrentIsPassword(element, &password)) && !password) {
            text = read_accessible_selection(element, &point, NULL);
        }
        if (text || password) break;
        IUIAutomationElement *parent = NULL;
        IUIAutomationTreeWalker_GetParentElement(walker, element, &parent);
        IUIAutomationElement_Release(element);
        element = parent;
    }
    if (element) IUIAutomationElement_Release(element);
    IUIAutomationTreeWalker_Release(walker);
    return text;
}

TextSelection capture_selected_text(InputTarget target, POINT selection_start, bool allow_copy,
                                    wchar_t **out_text) {
    *out_text = NULL;
    if (!input_target_is_current(target)) return SELECTION_UNVERIFIED;

    bool password = false;
    bool empty = false;
    wchar_t *text = NULL;
    if (native_edit_kind(target.focus) == 1) {
        if (GetWindowLongPtrW(target.focus, GWL_STYLE) & ES_PASSWORD) return SELECTION_UNVERIFIED;
        text = read_native_selection(target.focus, &empty);
        if (GetWindowLongPtrW(target.focus, GWL_STYLE) & ES_READONLY) empty = false;
    } else {
        bool com_initialized = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
        IUIAutomation *automation = com_initialized ? make_automation() : NULL;
        if (automation) {
            IUIAutomationElement *element = focused_element(automation, &password);
            bool point_in_editor = false;
            if (element) {
                text = read_accessible_selection(element, NULL, &empty);
                empty = empty && is_shortcut_editor(element);
                RECT bounds;
                point_in_editor = empty &&
                    SUCCEEDED(IUIAutomationElement_get_CurrentBoundingRectangle(element, &bounds)) &&
                    PtInRect(&bounds, selection_start);
                empty = point_in_editor;
                IUIAutomationElement_Release(element);
            }
            if (!text && !password && !point_in_editor &&
                GetAncestor(WindowFromPoint(selection_start), GA_ROOT) == target.window) {
                text = read_selection_at_point(automation, selection_start);
                if (!text) {
                    IUIAutomationElement *edit = edit_at_point(automation, target.window, selection_start);
                    if (edit) {
                        text = read_accessible_selection(edit, &selection_start, &empty);
                        empty = empty && is_shortcut_editor(edit);
                        IUIAutomationElement_Release(edit);
                    }
                }
            }
            IUIAutomation_Release(automation);
        }
        if (com_initialized) CoUninitialize();
        // Cage's host editor reports an empty selection while the guest Desktop has selected text.
        if (!text && !password && allow_copy && input_target_is_current(target) &&
            (!empty || cage_window(target.window))) {
            WORD key = terminal_window(target.window) || terminal_window(target.focus) ? VK_INSERT : 'C';
            text = copy_target_text(target, key, COPY_SELECTION, NULL, CLIPBOARD_COPY_MS);
        }
    }

    if (!text) return empty && input_target_is_current(target) ? SELECTION_EMPTY : SELECTION_UNVERIFIED;
    size_t start = wcsspn(text, L" \t\r\n\u00a0\u3000");
    size_t end = wcslen(text);
    while (end > start && wcschr(L" \t\r\n\u00a0\u3000", text[end - 1])) end--;
    if (end == start || !input_target_is_current(target)) {
        free(text);
        return SELECTION_UNVERIFIED;
    }
    memmove(text, text + start, (end - start) * sizeof(*text));
    text[end - start] = L'\0';
    *out_text = text;
    return SELECTION_TEXT;
}
