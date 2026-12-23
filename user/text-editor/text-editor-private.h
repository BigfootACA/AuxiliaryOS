/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H
#define AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H

#include<gui/text-editor.h>
#include<gui/utf8.h>
#include<gui/lvgl-window.h>
#include<lvgl.h>
#include<sys/un.h>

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
/* A prompt's button was chosen; text, unless NULL, is what its field reads. */
extern void text_editor_answer(
	gui_text_editor*editor,text_editor_dialog_control control,const char*text
);
extern const char*text_editor_prompt_label(gui_text_editor_mode mode);
extern const char*text_editor_dialog_primary_label(gui_text_editor_mode mode);
extern const char*text_editor_dialog_secondary_label(gui_text_editor_mode mode);

typedef struct text_editor_surface text_editor_surface;

/* The edit area: the drawn document with its pointer and key handling. */
struct text_editor_surface{
	gui_text_editor*editor;
	lv_obj_t*obj;
	lv_obj_t*extent;
	const lv_font_t*font;
	int32_t line_height;
	int32_t space_width;
	int32_t gutter;
	int32_t text_pad;
	char socket_path[UNIX_PATH_MAX];
	uint32_t window_id;
	bool ime_visible;
	bool touch_input;
	bool dragging;
	uint32_t tap_time;
	lv_point_t tap_point;
	bool shift;
	bool control;
	bool alt;
	/* The document changed and what surrounds it has to follow; reveal keeps the cursor in view. */
	void(*changed)(bool reveal,void*opaque);
	void*opaque;
};

/* Binds surface to editor and the manager on output: 0, or -1 and errno. */
extern int text_editor_surface_init(text_editor_surface*surface,gui_text_editor*editor,unsigned output);
/* A child of parent that shows the document and takes the input meant for it. */
extern lv_obj_t*text_editor_surface_create(text_editor_surface*surface,lv_obj_t*parent);
/* Sizes and draws the document as the model holds it now. */
extern void text_editor_surface_refresh(text_editor_surface*surface,bool reveal);
/* One event of the window: focus, modifiers, shortcuts and the kind of pointer. */
extern void text_editor_surface_event(text_editor_surface*surface,const struct window_event*event);
/* Shows or hides the input method as focus and the prompt call for. */
extern void text_editor_surface_sync_ime(text_editor_surface*surface);
/* Hides an input method still shown. */
extern void text_editor_surface_release(text_editor_surface*surface);
/* The file's name, or what a new one is called. */
extern const char*text_editor_name(const gui_text_editor*editor);
/* The line and column of the cursor in words. */
extern void text_editor_position(gui_text_editor*editor,char*buffer,size_t size);
/* Opens path, or names a new file there that the first save creates. */
extern int text_editor_open_path(gui_text_editor*editor,const char*path);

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
/*
 * A gui_text_editor_backend_ops save keeping the mode, owner and links, atomic
 * where a rename can keep them too.
 */
extern int text_editor_atomic_save(void*opaque,const char*path,const char*data,size_t length);
/* The editor window, used by tests while a menu dialog is open. */
extern aux_lv_window*editor_window(void);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void editor_build(lv_obj_t*screen,void*opaque);
extern int editor_event(const struct window_event*event,void*opaque);
/* Draws what the model holds now, rather than once LVGL runs its timers. */
extern void editor_sync_now(void);

#endif
