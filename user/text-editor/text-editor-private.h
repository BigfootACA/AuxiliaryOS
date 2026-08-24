/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H
#define AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H

#include<gui/accessibility.h>
#include<gui/text-editor.h>
#include<gui/window-client.h>

#define TEXT_EDITOR_TOOLBAR_HEIGHT 36U
#define TEXT_EDITOR_PATH_HEIGHT 28U
#define TEXT_EDITOR_STATUS_HEIGHT 24U
#define TEXT_EDITOR_GUTTER_WIDTH 52U
#define TEXT_EDITOR_TEXT_PADDING 6U
#define TEXT_EDITOR_TAB_COLUMNS 4U
#define TEXT_EDITOR_SCROLL_LINES 3U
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

extern void text_editor_set_status(gui_text_editor*editor,const char*message,int code);
extern void text_editor_history_clear(gui_text_editor_history*history);
extern void text_editor_history_discard_redo(gui_text_editor_history*history);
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
extern int text_editor_begin_prompt(
	gui_text_editor*editor,gui_text_editor_mode mode,const char*initial
);
extern int text_editor_execute_pending(gui_text_editor*editor);
extern int text_editor_handle_key(
	gui_text_editor*editor,uint16_t code,int32_t value,
	uint32_t width,uint32_t height,const gui_font*font
);
extern int text_editor_reveal_cursor(
	gui_text_editor*editor,uint32_t width,uint32_t height,const gui_font*font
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
