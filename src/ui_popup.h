#ifndef GT_UI_POPUP_H
#define GT_UI_POPUP_H

#include "clipboard_input.h"

void ui_popup_init(HINSTANCE hInst, HWND hwndMain);
void ui_popup_shutdown(void);

void ui_dots_show(InputTarget target, POINT anchor);
void ui_dots_hide(void);

void ui_card_show(POINT pt, const wchar_t *title, const wchar_t *body, bool is_loading);
void ui_card_hide(bool force);
bool ui_card_is_visible(void);
bool ui_card_is_pinned(void);
HWND ui_card_get_hwnd(void);

void ui_tray_menu_show(POINT pt);
void ui_tray_menu_hide(void);

bool ui_is_popup_window(HWND hwnd);

#endif /* GT_UI_POPUP_H */
