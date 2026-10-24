/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_TEXT_EDIT_H
#define AUXILIARYOS_GUI_TEXT_EDIT_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef enum gui_text_edit_move gui_text_edit_move;
typedef enum gui_text_edit_command gui_text_edit_command;
typedef struct gui_text_edit gui_text_edit;

enum gui_text_edit_move{
	GUI_TEXT_MOVE_PREVIOUS,
	GUI_TEXT_MOVE_NEXT,
	GUI_TEXT_MOVE_PREVIOUS_WORD,
	GUI_TEXT_MOVE_NEXT_WORD,
	GUI_TEXT_MOVE_LINE_START,
	GUI_TEXT_MOVE_LINE_END,
	GUI_TEXT_MOVE_DOCUMENT_START,
	GUI_TEXT_MOVE_DOCUMENT_END,
};

enum gui_text_edit_command{
	GUI_TEXT_COMMAND_BACKSPACE,
	GUI_TEXT_COMMAND_DELETE,
	GUI_TEXT_COMMAND_SELECT_ALL,
};

struct gui_text_edit{
	char*text;
	size_t length;
	size_t capacity;
	size_t cursor;
	size_t anchor;
};

extern int gui_text_edit_init(gui_text_edit*edit,char*buffer,size_t capacity,size_t length);
extern int gui_text_edit_set_text(gui_text_edit*edit,const char*text,size_t length);
extern bool gui_text_edit_has_selection(const gui_text_edit*edit);
extern int gui_text_edit_selection(const gui_text_edit*edit,size_t*start,size_t*end);
extern int gui_text_edit_set_selection(gui_text_edit*edit,size_t anchor,size_t cursor);
extern int gui_text_edit_move_cursor(gui_text_edit*edit,gui_text_edit_move move,bool extend);
extern int gui_text_edit_select_word(gui_text_edit*edit,size_t offset);
extern int gui_text_edit_insert(gui_text_edit*edit,const char*text,size_t length);
extern int gui_text_edit_apply_command(gui_text_edit*edit,gui_text_edit_command command);
extern int gui_text_edit_copy_selection(
	const gui_text_edit*edit,char*output,size_t capacity,size_t*length
);

#ifdef __cplusplus
}
#endif

#endif
