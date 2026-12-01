#ifndef GT_COMMON_H
#define GT_COMMON_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef UNICODE
#define UNICODE
#endif

#ifndef _UNICODE
#define _UNICODE
#endif

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "resource.h"

#ifdef GT_ENABLE_COMMON_CONTROLS_MANIFEST
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

#define MAGIC_EXTRA_INFO    ((ULONG_PTR)0x47545258ULL) /* 'GTRX' */

#define WM_APP_TRAYICON         (WM_APP + 1)
#define WM_APP_START_TRANSLATE  (WM_APP + 4)
#define WM_APP_REWRITE_STATUS   (WM_APP + 5)
#define WM_APP_TRANSLATE_DONE   (WM_APP + 6)
#define WM_APP_OPEN_SETTINGS    (WM_APP + 7)
#define WM_APP_HIDE_POPUPS      (WM_APP + 8)
#define WM_APP_TEST_API_DONE    (WM_APP + 9)
#define WM_APP_ARM_REWRITE      (WM_APP + 10)
#define WM_APP_CANCEL_REWRITE   (WM_APP + 11)
#define WM_APP_MODELS_DONE      (WM_APP + 12)
#define WM_APP_TRANSLATE_FINISHED (WM_APP + 13)

enum {
    IDM_TOGGLE_TRIPLE_SPACE = 2001,
    IDM_TOGGLE_SELECTION,
    IDM_TOGGLE_AUTO_TRANS,
    IDM_OPEN_SETTINGS,
    IDM_OPEN_CONFIG_FILE,
    IDM_EXIT
};

typedef struct {
    LONG   seq;
    char  *title_utf8;
    char  *body_utf8;
    POINT  anchor_pt;
} TranslateResultMsg;

typedef struct {
    LONG   seq;
    bool   ok;
    DWORD  elapsed_ms;
    char  *message_utf8;
} TestApiResultMsg;

static inline wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    if (s[0] == '\0') {
        wchar_t *empty = (wchar_t *)calloc(1, sizeof(wchar_t));
        return empty;
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)needed * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, needed) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static inline char *wide_to_utf8_alloc(const wchar_t *w) {
    if (!w) return NULL;
    if (w[0] == L'\0') {
        char *empty = (char *)calloc(1, 1);
        return empty;
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) return NULL;
    char *s = (char *)malloc((size_t)needed);
    if (!s) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, s, needed, NULL, NULL) <= 0) {
        free(s);
        return NULL;
    }
    return s;
}

static inline void safe_strcpy(char *dst, size_t dst_size, const char *src) {
    if (!dst || dst_size == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t len = strlen(src);
    if (len >= dst_size) len = dst_size - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static inline int dpi_scale(int value, UINT dpi) {
    if (dpi == 0) dpi = 96;
    return MulDiv(value, (int)dpi, 96);
}

static inline UINT get_dpi_for_point(POINT pt) {
    HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    typedef HRESULT (WINAPI *PFN_GetDpiForMonitor)(HMONITOR, int, UINT *, UINT *);
    static PFN_GetDpiForMonitor pGetDpiForMonitor = NULL;
    static bool checked = false;
    if (!checked) {
        checked = true;
        HMODULE hShcore = LoadLibraryW(L"shcore.dll");
        if (hShcore) {
            pGetDpiForMonitor = (PFN_GetDpiForMonitor)GetProcAddress(hShcore, "GetDpiForMonitor");
        }
    }
    if (pGetDpiForMonitor && hMon) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(pGetDpiForMonitor(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            return dx;
        }
    }
    HDC hdc = GetDC(NULL);
    UINT dpi = hdc ? (UINT)GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(NULL, hdc);
    return dpi > 0 ? dpi : 96;
}

static inline UINT get_dpi_for_hwnd(HWND hwnd) {
    typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
    static PFN_GetDpiForWindow pGetDpiForWindow = NULL;
    static bool checked = false;
    if (!checked) {
        checked = true;
        HMODULE hUser = GetModuleHandleW(L"user32.dll");
        if (hUser) {
            pGetDpiForWindow = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        }
    }
    if (pGetDpiForWindow && hwnd) {
        UINT dpi = pGetDpiForWindow(hwnd);
        if (dpi > 0) return dpi;
    }
    POINT pt = {0, 0};
    if (hwnd) {
        RECT rc;
        if (GetWindowRect(hwnd, &rc)) {
            pt.x = rc.left;
            pt.y = rc.top;
            return get_dpi_for_point(pt);
        }
    }
    return get_dpi_for_point(pt);
}

static inline char *gt_strdup(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1);
    if (!copy) return NULL;
    memcpy(copy, s, len + 1);
    return copy;
}

static inline wchar_t *gt_wcsdup(const wchar_t *s) {
    if (!s) return NULL;
    size_t len = wcslen(s);
    wchar_t *copy = (wchar_t *)malloc((len + 1) * sizeof(wchar_t));
    if (!copy) return NULL;
    memcpy(copy, s, (len + 1) * sizeof(wchar_t));
    return copy;
}

#endif /* GT_COMMON_H */
