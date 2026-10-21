/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H
#define AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H

#include<gui/accessibility.h>
#include<gui/style.h>
#include<gui/text-editor.h>
#include<gui/window-client.h>

/*
 * Chrome metrics come from the shared style so the editor matches the other
 * apps and grows touch-sized targets on a narrow screen.
 */
#define TEXT_EDITOR_TOOLBAR_HEIGHT (gui_style_current()->bar)
#define TEXT_EDITOR_PATH_HEIGHT (gui_style_current()->bar)
#define TEXT_EDITOR_STATUS_HEIGHT (gui_style_current()->status)
/* Lengths below are given at the base density and follow the style's. */
#define TEXT_EDITOR_GUTTER_WIDTH gui_style_px(52U)
#define TEXT_EDITOR_TEXT_PADDING gui_style_px(6U)
#define TEXT_EDITOR_TAB_COLUMNS 4U
#define TEXT_EDITOR_SCROLL_LINES 3U
#define TEXT_EDITOR_TOUCH_SCROLL_THRESHOLD gui_style_px(8U)
#define TEXT_EDITOR_WINDOW_WIDTH gui_style_px(960U)
#define TEXT_EDITOR_WINDOW_HEIGHT gui_style_px(640U)
#define TEXT_EDITOR_CONTEXT_MENU_WIDTH ((uint32_t)gui_style_current()->row*5U)
#define TEXT_EDITOR_CONTEXT_MENU_ITEM_HEIGHT ((uint32_t)gui_style_current()->row)
#define TEXT_EDITOR_DIALOG_MARGIN (gui_style_current()->pad)
#define TEXT_EDITOR_DIALOG_BUTTON_HEIGHT (gui_style_current()->control)
#define TEXT_EDITOR_DIALOG_BUTTON_GAP (gui_style_current()->gap)
#define TEXT_EDITOR_ACCESSIBILITY_TEXT_MAX (64U*1024U)
#define TEXT_EDITOR_ACCESSIBILITY_NODE_CAPACITY 24U
#define TEXT_EDITOR_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define TEXT_EDITOR_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_ID UINT64_C(3)
#define TEXT_EDITOR_ACCESSIBILITY_PATH_ID UINT64_C(4)
#define TEXT_EDITOR_ACCESSIBILITY_DOCUMENT_ID UINT64_C(5)
#define TEXT_EDITOR_ACCESSIBILITY_STATUS_ID UINT64_C(6)
#define TEXT_EDITOR_ACCESSIBILITY_TOOLBAR_BASE UINT64_C(100)
#define TEXT_EDITOR_ACCESSIBILITY_PROMPT_ID UINT64_C(200)
#define TEXT_EDITOR_ACCESSIBILITY_DIALOG_ID UINT64_C(201)
#define TEXT_EDITOR_ACCESSIBILITY_DIALOG_CANCEL_ID UINT64_C(202)
#define TEXT_EDITOR_ACCESSIBILITY_DIALOG_PRIMARY_ID UINT64_C(203)
#define TEXT_EDITOR_ACCESSIBILITY_DIALOG_SECONDARY_ID UINT64_C(204)
#define TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_ID UINT64_C(300)
#define TEXT_EDITOR_ACCESSIBILITY_CONTEXT_MENU_BASE UINT64_C(320)

typedef enum text_editor_pointer_target text_editor_pointer_target;
typedef struct text_editor_layout text_editor_layout;

enum text_editor_pointer_target{
	TEXT_EDITOR_POINTER_NONE,
	TEXT_EDITOR_POINTER_DOCUMENT,
	TEXT_EDITOR_POINTER_PROMPT_FIELD,
	TEXT_EDITOR_POINTER_DIALOG_PRIMARY,
	TEXT_EDITOR_POINTER_DIALOG_SECONDARY,
	TEXT_EDITOR_POINTER_DIALOG_CANCEL,
	TEXT_EDITOR_POINTER_TOOLBAR_BASE=100,
	TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE=200,
};

struct text_editor_layout{
	/* Touch layout: the toolbar wraps to two rows below the document. */
	bool compact;
	gui_rect frame;
	gui_rect toolbar;
	gui_rect path;
	gui_rect body;
	gui_rect status;
	gui_rect toolbar_controls[8];
	size_t toolbar_count;
	gui_rect context_menu;
	gui_rect context_menu_controls[6];
	size_t context_menu_count;
	gui_rect dialog;
	gui_rect dialog_field;
	gui_rect dialog_primary;
	gui_rect dialog_secondary;
	gui_rect dialog_cancel;
};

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
extern void text_editor_prompt_view(
	const gui_text_editor*editor,size_t columns,
	size_t*start,size_t*end,size_t*cursor_column
);
extern int text_editor_begin_prompt(
	gui_text_editor*editor,gui_text_editor_mode mode,const char*initial
);
extern int text_editor_execute_pending(gui_text_editor*editor);
extern int text_editor_activate_control(
	gui_text_editor*editor,text_editor_pointer_target target
);
extern int text_editor_handle_key(
	gui_text_editor*editor,uint16_t code,int32_t value,
	uint32_t width,uint32_t height,const gui_font*font
);
extern int text_editor_reveal_cursor(
	gui_text_editor*editor,uint32_t width,uint32_t height,const gui_font*font
);
extern size_t text_editor_toolbar_control_count(void);
extern const char*text_editor_toolbar_control_label(size_t index);
extern gui_text_editor_action text_editor_toolbar_control_action(size_t index);
extern bool text_editor_toolbar_control_enabled(
	const gui_text_editor*editor,size_t index
);
extern size_t text_editor_context_menu_control_count(void);
extern const char*text_editor_context_menu_control_label(size_t index);
extern gui_text_editor_action text_editor_context_menu_control_action(size_t index);
extern bool text_editor_context_menu_control_enabled(
	const gui_text_editor*editor,size_t index
);
extern void text_editor_context_menu_open(
	gui_text_editor*editor,int32_t x,int32_t y,size_t focus
);
extern void text_editor_context_menu_close(gui_text_editor*editor);
extern const char*text_editor_prompt_label(gui_text_editor_mode mode);
extern const char*text_editor_dialog_primary_label(gui_text_editor_mode mode);
extern const char*text_editor_dialog_secondary_label(gui_text_editor_mode mode);
extern int text_editor_layout_build(
	const gui_text_editor*editor,const gui_rect*frame,
	const gui_font*font,text_editor_layout*layout
);
extern text_editor_pointer_target text_editor_layout_hit(
	const gui_text_editor*editor,const text_editor_layout*layout,
	int64_t x,int64_t y
);

typedef struct text_editor_accessibility text_editor_accessibility;

struct text_editor_accessibility{
	gui_accessibility_node nodes[TEXT_EDITOR_ACCESSIBILITY_NODE_CAPACITY];
	gui_accessibility_tree tree;
	uint64_t focused_id;
	char*text;
	size_t text_capacity;
	size_t text_length;
};

extern int text_editor_accessibility_init(
	text_editor_accessibility*accessibility
);
extern void text_editor_accessibility_destroy(
	text_editor_accessibility*accessibility
);
extern int text_editor_accessibility_build(
	text_editor_accessibility*accessibility,
	const gui_text_editor*editor,uint32_t width,uint32_t height
);
extern int text_editor_accessibility_publish(
	text_editor_accessibility*accessibility,const gui_text_editor*editor,
	gui_window_client*client,uint32_t width,uint32_t height
);
extern int text_editor_accessibility_handle_event(
	text_editor_accessibility*accessibility,gui_text_editor*editor,
	const struct window_event*event,uint32_t width,uint32_t height
);

#endif
