#ifndef GT_CLIPBOARD_INPUT_H
#define GT_CLIPBOARD_INPUT_H

#include "common.h"

typedef struct {
    HWND window;
    HWND focus;
    volatile LONG *revision;
    LONG observed_revision;
    POINT click;
    bool has_click;
} InputTarget;

typedef struct {
    InputTarget target;
    wchar_t *original;
    void *automation;
    void *element;
    bool com_initialized;
    bool shortcut_editor;
    bool copied_draft;
    bool hit_tested;
    bool cage_draft;
    bool feishu_draft;
} EditorSnapshot;

typedef enum {
    REWRITE_TYPED,
    REWRITE_IME
} RewriteGesture;

typedef enum {
    SELECTION_UNVERIFIED,
    SELECTION_TEXT,
    SELECTION_EMPTY
} TextSelection;

InputTarget input_target_current(volatile LONG *revision);
bool input_target_is_current(InputTarget target);
bool editor_capture(InputTarget target, RewriteGesture gesture, EditorSnapshot *snapshot,
                    wchar_t **source);
bool editor_progress_anchor(const EditorSnapshot *snapshot, POINT *anchor);
bool editor_replace(EditorSnapshot *snapshot, const wchar_t *text);
void editor_snapshot_free(EditorSnapshot *snapshot);
TextSelection capture_selected_text(InputTarget target, POINT selection_start, bool allow_copy,
                                    wchar_t **out_text);
bool clipboard_set_text(HWND owner, const wchar_t *text);
bool strip_verified_triple_spaces(wchar_t *text);

#endif
