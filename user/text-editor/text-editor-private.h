/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H
#define AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H

#include<gui/text-editor.h>
#include<gui/utf8.h>
#include<gui/lvgl-window.h>
#include<lvgl.h>

#define TEXT_EDITOR_TAB_COLUMNS 4U

/* The buttons of a prompt or of the question whether to save. */
typedef enum text_editor_dialog_control{
	TEXT_EDITOR_DIALOG_PRIMARY,
	TEXT_EDITOR_DIALOG_SECONDARY,
	TEXT_EDITOR_DIALOG_CANCEL,
}text_editor_dialog_control;

extern void text_editor_set_status(gui_text_editor*editor,const char*message,int code);
extern void text_editor_history_clear(gui_text_editor_history*history);
extern void text_editor_history_destroy(gui_text_editor_history*history);
extern void text_editor_history_discard_redo(gui_text_editor_history*history);
extern int text_editor_history_prepare(gui_text_editor_history*history,size_t bytes);
extern int text_editor_history_commit(
	gui_text_editor_history*history,gui_text_editor_history_entry*entry
);
extern int text_editor_replace_range(
	gui_text_editor*editor,size_t start,size_t end,
	const char*text,size_t length,bool record
);
extern int text_editor_replace_raw(
	gui_text_editor*editor,size_t start,size_t end,
	const char*text,size_t length
);
extern void text_editor_refresh_metrics(gui_text_editor*editor);
extern void text_editor_invalidate_line_cache(gui_text_editor*editor);
extern const char*text_editor_find_text(const gui_text_editor*editor);
extern const char*text_editor_replace_text(const gui_text_editor*editor);
extern int text_editor_set_find_text(gui_text_editor*editor,const char*text,size_t length);
extern int text_editor_prompt_set(gui_text_editor*editor,const char*text,size_t length);
extern int text_editor_prompt_insert(gui_text_editor*editor,const char*text,size_t length);
extern int text_editor_begin_prompt(
	gui_text_editor*editor,gui_text_editor_mode mode,const char*initial
);
extern int text_editor_execute_pending(gui_text_editor*editor);
extern int text_editor_activate_control(
	gui_text_editor*editor,text_editor_dialog_control control
);
extern const char*text_editor_prompt_label(gui_text_editor_mode mode);
extern const char*text_editor_dialog_primary_label(gui_text_editor_mode mode);
extern const char*text_editor_dialog_secondary_label(gui_text_editor_mode mode);

/* The window over one document, for main and the selftest. */
extern gui_text_editor*editor_model(void);
/* Readies the document with backend and the manager on output: 0, or -1 and errno. */
extern int editor_ui_init(const gui_text_editor_backend_ops*backend,void*opaque,unsigned output);
/* Opens path, or names a new file there that the first save creates. */
extern int editor_open_initial(const char*path);
/* The menu's topmost LVGL display, used by tests while the menu is open. */
extern lv_display_t*editor_menu_display(void);
/* The menu button, used by tests to inspect keyboard focus. */
extern lv_obj_t*editor_menu_button(void);
/* The prompt/confirm display, or NULL while the editor has no dialog. */
extern lv_display_t*editor_dialog_display(void);
/* Hides an input method still shown and releases the document. */
extern void editor_ui_destroy(void);
/* The editor window, used by tests while a menu dialog is open. */
extern aux_lv_window*editor_window(void);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void editor_build(lv_obj_t*screen,void*opaque);
/* Builds only the reusable document surface under parent. */
extern lv_obj_t*editor_surface_build(lv_obj_t*parent,void*opaque);
/* Refreshes a surface built without the native app chrome. */
extern void editor_surface_sync(void);
extern int editor_event(const struct window_event*event,void*opaque);
/* Draws what the model holds now, rather than once LVGL runs its timers. */
extern void editor_sync_now(void);

#endif
