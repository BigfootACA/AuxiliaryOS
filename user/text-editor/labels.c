/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"

const char*text_editor_prompt_label(gui_text_editor_mode mode){
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_OPEN:return "Open file";
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:return "Save file as";
	case GUI_TEXT_EDITOR_MODE_FIND:return "Find text";
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:return "Find text";
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:return "Replace with";
	case GUI_TEXT_EDITOR_MODE_EDIT:
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:return "";
	}
	return "";
}

const char*text_editor_dialog_primary_label(gui_text_editor_mode mode){
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_OPEN:return "Open";
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:return "Save";
	case GUI_TEXT_EDITOR_MODE_FIND:return "Find";
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:return "Next";
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:return "Replace";
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:return "Save";
	case GUI_TEXT_EDITOR_MODE_EDIT:return "";
	}
	return "";
}

const char*text_editor_dialog_secondary_label(gui_text_editor_mode mode){
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:return "Replace all";
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:return "Discard";
	case GUI_TEXT_EDITOR_MODE_EDIT:
	case GUI_TEXT_EDITOR_MODE_OPEN:
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:
	case GUI_TEXT_EDITOR_MODE_FIND:
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:return "";
	}
	return "";
}
