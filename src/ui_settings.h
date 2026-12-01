#ifndef GT_UI_SETTINGS_H
#define GT_UI_SETTINGS_H

#include "common.h"

typedef void (*SettingsChangedCallback)(void);

void ui_settings_init(HINSTANCE hInst, HWND hwndMain, SettingsChangedCallback on_changed);
void ui_settings_show(void);
HWND ui_settings_get_hwnd(void);
bool ui_settings_is_own_window(HWND hwnd);
bool ui_settings_handle_key(const MSG *msg);
void ui_settings_sync_external_toggles(void);
void ui_settings_on_test_done(const TestApiResultMsg *res);
void ui_settings_on_models_done(LPARAM result);
void ui_settings_shutdown(void);

#endif /* GT_UI_SETTINGS_H */
