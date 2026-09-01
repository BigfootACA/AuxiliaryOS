/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_TEXT_EDITOR_H
#define AUXILIARYOS_GUI_TEXT_EDITOR_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/scroll.h>
#include<gui/text-edit.h>
#include<gui/theme.h>
#include<sys/window.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_TEXT_EDITOR_DOCUMENT_MAX (16U*1024U*1024U)
#define GUI_TEXT_EDITOR_CLIPBOARD_MAX (4U*1024U*1024U)
#define GUI_TEXT_EDITOR_HISTORY_BYTES_MAX (4U*1024U*1024U)
#define GUI_TEXT_EDITOR_HISTORY_MAX 128U
#define GUI_TEXT_EDITOR_PATH_MAX 4096U
#define GUI_TEXT_EDITOR_FIND_MAX 1024U
#define GUI_TEXT_EDITOR_REPLACE_MAX 1024U
#define GUI_TEXT_EDITOR_STATUS_MAX 160U

typedef enum gui_text_editor_action gui_text_editor_action;
typedef enum gui_text_editor_mode gui_text_editor_mode;
typedef enum gui_text_editor_pending gui_text_editor_pending;
typedef struct gui_text_editor_backend_ops gui_text_editor_backend_ops;
typedef struct gui_text_editor_history_entry gui_text_editor_history_entry;
typedef struct gui_text_editor_history gui_text_editor_history;
typedef struct gui_text_editor gui_text_editor;

enum gui_text_editor_action{
	GUI_TEXT_EDITOR_ACTION_NEW,
	GUI_TEXT_EDITOR_ACTION_OPEN,
	GUI_TEXT_EDITOR_ACTION_SAVE,
	GUI_TEXT_EDITOR_ACTION_SAVE_AS,
	GUI_TEXT_EDITOR_ACTION_CUT,
	GUI_TEXT_EDITOR_ACTION_COPY,
	GUI_TEXT_EDITOR_ACTION_PASTE,
	GUI_TEXT_EDITOR_ACTION_UNDO,
	GUI_TEXT_EDITOR_ACTION_REDO,
	GUI_TEXT_EDITOR_ACTION_FIND,
	GUI_TEXT_EDITOR_ACTION_FIND_NEXT,
	GUI_TEXT_EDITOR_ACTION_REPLACE,
	GUI_TEXT_EDITOR_ACTION_SELECT_ALL,
	GUI_TEXT_EDITOR_ACTION_QUIT,
	GUI_TEXT_EDITOR_ACTION_CONFIRM_DISCARD,
	GUI_TEXT_EDITOR_ACTION_CANCEL,
};

enum gui_text_editor_mode{
	GUI_TEXT_EDITOR_MODE_EDIT,
	GUI_TEXT_EDITOR_MODE_OPEN,
	GUI_TEXT_EDITOR_MODE_SAVE_AS,
	GUI_TEXT_EDITOR_MODE_FIND,
	GUI_TEXT_EDITOR_MODE_REPLACE_FIND,
	GUI_TEXT_EDITOR_MODE_REPLACE_WITH,
	GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD,
};

enum gui_text_editor_pending{
	GUI_TEXT_EDITOR_PENDING_NONE,
	GUI_TEXT_EDITOR_PENDING_NEW,
	GUI_TEXT_EDITOR_PENDING_OPEN,
	GUI_TEXT_EDITOR_PENDING_QUIT,
};

struct gui_text_editor_backend_ops{
	int(*load)(
		void*opaque,const char*path,char**data,size_t*length,size_t limit
	);
	int(*save)(
		void*opaque,const char*path,const char*data,size_t length
	);
	int(*clipboard_set)(void*opaque,const char*text,size_t length);
	int(*clipboard_get)(
		void*opaque,char**text,size_t*length,size_t limit
	);
};

struct gui_text_editor_history_entry{
	char*removed;
	char*inserted;
	size_t offset;
	size_t removed_length;
	size_t inserted_length;
	size_t cursor_before;
	size_t anchor_before;
	size_t cursor_after;
	size_t anchor_after;
	uint64_t revision_before;
	uint64_t revision_after;
};

struct gui_text_editor_history{
	gui_text_editor_history_entry entries[GUI_TEXT_EDITOR_HISTORY_MAX];
	size_t count;
	size_t index;
	size_t bytes;
};

struct gui_text_editor{
	const gui_text_editor_backend_ops*backend;
	void*backend_opaque;
	gui_text_edit document;
	gui_text_edit prompt;
	gui_text_editor_history history;
	gui_scroll_view scroll;
	char*clipboard;
	size_t clipboard_length;
	size_t clipboard_capacity;
	char path[GUI_TEXT_EDITOR_PATH_MAX];
	char find_text[GUI_TEXT_EDITOR_FIND_MAX];
	char replace_text[GUI_TEXT_EDITOR_REPLACE_MAX];
	char prompt_buffer[GUI_TEXT_EDITOR_PATH_MAX];
	char pending_path[GUI_TEXT_EDITOR_PATH_MAX];
	char status[GUI_TEXT_EDITOR_STATUS_MAX];
	size_t line_count;
	size_t max_columns;
	size_t preferred_column;
	size_t cached_line;
	size_t cached_offset;
	size_t context_menu_focus;
	uint64_t revision;
	uint64_t saved_revision;
	uint64_t next_revision;
	int status_code;
	gui_text_editor_mode mode;
	gui_text_editor_pending pending;
	gui_text_editor_action pointer_action;
	uint32_t touch_slot;
	uint32_t pointer_target;
	int32_t context_menu_x;
	int32_t context_menu_y;
	int64_t touch_start_x;
	int64_t touch_start_y;
	int64_t touch_last_x;
	int64_t touch_last_y;
	bool preferred_column_valid;
	bool resume_pending_after_save;
	bool quit_requested;
	bool focused;
	bool shift_pressed;
	bool control_pressed;
	bool alt_pressed;
	bool caps_lock;
	bool pointer_down;
	bool pointer_toolbar;
	bool pointer_selecting;
	bool touch_active;
	bool touch_scroll_candidate;
	bool touch_scrolling;
	bool context_menu_visible;
};

extern int gui_text_editor_init(
	gui_text_editor*editor,const gui_text_editor_backend_ops*backend,
	void*backend_opaque
);
extern int gui_text_editor_destroy(gui_text_editor*editor);
extern bool gui_text_editor_modified(const gui_text_editor*editor);
extern int gui_text_editor_new_document(gui_text_editor*editor);
extern int gui_text_editor_open_document(gui_text_editor*editor,const char*path);
extern int gui_text_editor_save_document(gui_text_editor*editor);
extern int gui_text_editor_save_document_as(gui_text_editor*editor,const char*path);

extern int gui_text_editor_insert(gui_text_editor*editor,const char*text,size_t length);
extern int gui_text_editor_delete(gui_text_editor*editor,bool backwards);
extern int gui_text_editor_copy(gui_text_editor*editor);
extern int gui_text_editor_cut(gui_text_editor*editor);
extern int gui_text_editor_paste(gui_text_editor*editor);
extern int gui_text_editor_undo(gui_text_editor*editor);
extern int gui_text_editor_redo(gui_text_editor*editor);
extern int gui_text_editor_move(
	gui_text_editor*editor,gui_text_edit_move move,bool extend
);
extern int gui_text_editor_move_vertical(
	gui_text_editor*editor,int direction,bool extend
);
extern int gui_text_editor_set_cursor(
	gui_text_editor*editor,size_t offset,bool extend
);
extern int gui_text_editor_cursor_position(
	const gui_text_editor*editor,size_t*line,size_t*column
);
extern int gui_text_editor_offset_at(
	gui_text_editor*editor,size_t line,size_t column,size_t*offset
);

extern int gui_text_editor_find(
	gui_text_editor*editor,const char*query,size_t length,bool wrap
);
extern int gui_text_editor_replace_next(
	gui_text_editor*editor,const char*query,size_t query_length,
	const char*replacement,size_t replacement_length,bool wrap
);
extern int gui_text_editor_replace_all(
	gui_text_editor*editor,const char*query,size_t query_length,
	const char*replacement,size_t replacement_length,size_t*count
);
extern int gui_text_editor_scroll(gui_text_editor*editor,int64_t x,int64_t y);
extern int gui_text_editor_dispatch(
	gui_text_editor*editor,gui_text_editor_action action,const char*text
);
extern int gui_text_editor_handle_window_event(
	gui_text_editor*editor,const struct window_event*event,
	uint32_t width,uint32_t height,const gui_font*font
);
extern int gui_text_editor_render(
	gui_text_editor*editor,gui_canvas*canvas,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
);
extern const gui_text_editor_backend_ops*gui_text_editor_posix_backend(void);

#ifdef __cplusplus
}
#endif

#endif
