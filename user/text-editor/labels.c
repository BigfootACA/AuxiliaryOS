/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/i18n.h>

/* The labels are msgids; the dialog translates them as it shows them. */
const char*text_editor_prompt_label(gui_text_editor_mode mode){
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_OPEN:return N_("Open file");
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:return N_("Save file as");
	case GUI_TEXT_EDITOR_MODE_FIND:return N_("Find text");
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:return N_("Find text");
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:return N_("Replace with");
	case GUI_TEXT_EDITOR_MODE_EDIT:
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:return "";
	}
	return "";
}

const char*text_editor_dialog_primary_label(gui_text_editor_mode mode){
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_OPEN:return N_("Open");
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:return N_("Save");
	case GUI_TEXT_EDITOR_MODE_FIND:return N_("Find");
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:return N_("Next");
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:return N_("Replace");
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:return N_("Save");
	case GUI_TEXT_EDITOR_MODE_EDIT:return "";
	}
	return "";
}

const char*text_editor_dialog_secondary_label(gui_text_editor_mode mode){
	switch(mode){
	case GUI_TEXT_EDITOR_MODE_REPLACE_WITH:return N_("Replace all");
	case GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD:return N_("Discard");
	case GUI_TEXT_EDITOR_MODE_EDIT:
	case GUI_TEXT_EDITOR_MODE_OPEN:
	case GUI_TEXT_EDITOR_MODE_SAVE_AS:
	case GUI_TEXT_EDITOR_MODE_FIND:
	case GUI_TEXT_EDITOR_MODE_REPLACE_FIND:return "";
	}
	return "";
}
