/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H
#define AUXILIARYOS_USER_TEXT_EDITOR_PRIVATE_H

#include<gui/text-editor.h>

#define TEXT_EDITOR_TOOLBAR_HEIGHT 36U
#define TEXT_EDITOR_PATH_HEIGHT 28U
#define TEXT_EDITOR_STATUS_HEIGHT 24U
#define TEXT_EDITOR_GUTTER_WIDTH 52U
#define TEXT_EDITOR_TEXT_PADDING 6U
#define TEXT_EDITOR_TAB_COLUMNS 4U
#define TEXT_EDITOR_SCROLL_LINES 3U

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

#endif
