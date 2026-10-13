/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<errno.h>
#include<limits.h>
#include<string.h>

typedef struct text_editor_toolbar_control text_editor_toolbar_control;

struct text_editor_toolbar_control{
	const char*label;
	uint32_t width;
	gui_text_editor_action action;
};

static const text_editor_toolbar_control text_editor_toolbar_controls[]={
	{"New",52,GUI_TEXT_EDITOR_ACTION_NEW},
	{"Open",56,GUI_TEXT_EDITOR_ACTION_OPEN},
	{"Save",56,GUI_TEXT_EDITOR_ACTION_SAVE},
	{"Save As",76,GUI_TEXT_EDITOR_ACTION_SAVE_AS},
	{"Undo",56,GUI_TEXT_EDITOR_ACTION_UNDO},
	{"Redo",56,GUI_TEXT_EDITOR_ACTION_REDO},
	{"Find",52,GUI_TEXT_EDITOR_ACTION_FIND},
	{"Replace",76,GUI_TEXT_EDITOR_ACTION_REPLACE},
};

static const text_editor_toolbar_control text_editor_context_menu_controls[]={
	{"Undo",0,GUI_TEXT_EDITOR_ACTION_UNDO},
	{"Redo",0,GUI_TEXT_EDITOR_ACTION_REDO},
	{"Cut",0,GUI_TEXT_EDITOR_ACTION_CUT},
	{"Copy",0,GUI_TEXT_EDITOR_ACTION_COPY},
	{"Paste",0,GUI_TEXT_EDITOR_ACTION_PASTE},
	{"Select all",0,GUI_TEXT_EDITOR_ACTION_SELECT_ALL},
};

static uint32_t text_editor_subtract(uint32_t value,uint32_t amount){
	return value>amount?value-amount:0;
}

static bool text_editor_rect_contains(const gui_rect*rect,int64_t x,int64_t y){
	return rect&&x>=rect->x&&y>=rect->y&&
		x<(int64_t)rect->x+rect->width&&y<(int64_t)rect->y+rect->height;
}

size_t text_editor_toolbar_control_count(void){
	return sizeof(text_editor_toolbar_controls)/sizeof(text_editor_toolbar_controls[0]);
}

const char*text_editor_toolbar_control_label(size_t index){
	if(index>=text_editor_toolbar_control_count())return "";
	return text_editor_toolbar_controls[index].label;
}

gui_text_editor_action text_editor_toolbar_control_action(size_t index){
	if(index>=text_editor_toolbar_control_count())return (gui_text_editor_action)-1;
	return text_editor_toolbar_controls[index].action;
}

bool text_editor_toolbar_control_enabled(
	const gui_text_editor*editor,size_t index
){
	gui_text_editor_action action;
	if(!editor||editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT||
		index>=text_editor_toolbar_control_count())return false;
	action=text_editor_toolbar_control_action(index);
	if(action==GUI_TEXT_EDITOR_ACTION_UNDO)return editor->history.index!=0;
	if(action==GUI_TEXT_EDITOR_ACTION_REDO)
		return editor->history.index<editor->history.count;
	return true;
}

size_t text_editor_context_menu_control_count(void){
	return sizeof(text_editor_context_menu_controls)/
		sizeof(text_editor_context_menu_controls[0]);
}

const char*text_editor_context_menu_control_label(size_t index){
	if(index>=text_editor_context_menu_control_count())return "";
	return text_editor_context_menu_controls[index].label;
}

gui_text_editor_action text_editor_context_menu_control_action(size_t index){
	if(index>=text_editor_context_menu_control_count())
		return (gui_text_editor_action)-1;
	return text_editor_context_menu_controls[index].action;
}

bool text_editor_context_menu_control_enabled(
	const gui_text_editor*editor,size_t index
){
	gui_text_editor_action action;
	if(!editor||editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT||
		index>=text_editor_context_menu_control_count())return false;
	action=text_editor_context_menu_control_action(index);
	if(action==GUI_TEXT_EDITOR_ACTION_UNDO)return editor->history.index!=0;
	if(action==GUI_TEXT_EDITOR_ACTION_REDO)
		return editor->history.index<editor->history.count;
	if(action==GUI_TEXT_EDITOR_ACTION_CUT||action==GUI_TEXT_EDITOR_ACTION_COPY)
		return gui_text_edit_has_selection(&editor->document);
	if(action==GUI_TEXT_EDITOR_ACTION_SELECT_ALL)return editor->document.length!=0;
	return true;
}

void text_editor_context_menu_close(gui_text_editor*editor){
	if(!editor)return;
	editor->context_menu_visible=false;
	editor->context_menu_x=0,editor->context_menu_y=0;
	editor->context_menu_focus=SIZE_MAX;
}

void text_editor_context_menu_open(
	gui_text_editor*editor,int32_t x,int32_t y,size_t focus
){
	if(!editor||editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)return;
	editor->context_menu_visible=true;
	editor->context_menu_x=x,editor->context_menu_y=y;
	if(focus<text_editor_context_menu_control_count()&&
		text_editor_context_menu_control_enabled(editor,focus)){
		editor->context_menu_focus=focus;
		return;
	}
	editor->context_menu_focus=SIZE_MAX;
	for(size_t index=0;index<text_editor_context_menu_control_count();index++)
		if(text_editor_context_menu_control_enabled(editor,index)){
			editor->context_menu_focus=index;
			break;
		}
}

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

static uint32_t text_editor_toolbar_height(bool compact){
	const gui_style*style=gui_style_current();
	if(!compact)return style->bar;
	return (uint32_t)style->control*2U+style->gap+style->pad;
}

static void text_editor_layout_regions(
	const gui_rect*frame,text_editor_layout*layout
){
	const gui_style*style=gui_style_current();
	uint32_t toolbar,path=TEXT_EDITOR_PATH_HEIGHT,status=TEXT_EDITOR_STATUS_HEIGHT;
	layout->frame=*frame;
	layout->compact=style->compact;
	toolbar=text_editor_toolbar_height(layout->compact);
	if(toolbar>frame->height)toolbar=frame->height;
	if(path>text_editor_subtract(frame->height,toolbar))
		path=text_editor_subtract(frame->height,toolbar);
	if(status>text_editor_subtract(frame->height,toolbar+path))
		status=text_editor_subtract(frame->height,toolbar+path);
	layout->status=(gui_rect){
		frame->x,frame->y+(int32_t)text_editor_subtract(frame->height,status),
		frame->width,status,
	};
	if(layout->compact){
		/*
		 * On a touch screen the path is the app bar and the actions sit
		 * within reach at the bottom, above the status strip.
		 */
		layout->path=(gui_rect){frame->x,frame->y,frame->width,path};
		layout->toolbar=(gui_rect){
			frame->x,layout->status.y-(int32_t)toolbar,frame->width,toolbar,
		};
		layout->body=(gui_rect){
			frame->x,layout->path.y+(int32_t)path,frame->width,
			text_editor_subtract(frame->height,toolbar+path+status),
		};
		return;
	}
	layout->toolbar=(gui_rect){frame->x,frame->y,frame->width,toolbar};
	layout->path=(gui_rect){
		frame->x,layout->toolbar.y+(int32_t)toolbar,frame->width,path,
	};
	layout->body=(gui_rect){
		frame->x,layout->path.y+(int32_t)path,frame->width,
		text_editor_subtract(frame->height,toolbar+path+status),
	};
}

static void text_editor_layout_toolbar(text_editor_layout*layout){
	const gui_style*style=gui_style_current();
	size_t count=text_editor_toolbar_control_count();
	uint32_t height=style->control;
	int32_t x=layout->toolbar.x+(int32_t)style->pad;
	int64_t right=(int64_t)layout->toolbar.x+layout->toolbar.width-style->pad;
	if(height>layout->toolbar.height)height=layout->toolbar.height;
	if(layout->compact&&count){
		/* Two even rows keep every action reachable without scrolling. */
		size_t columns=(count+1U)/2U;
		uint32_t span=text_editor_subtract(
			layout->toolbar.width,(uint32_t)style->pad*2U+
			(uint32_t)style->gap*(uint32_t)(columns-1U)
		);
		uint32_t width=(uint32_t)(span/columns),extra=(uint32_t)(span%columns);
		int32_t top=layout->toolbar.y+(int32_t)(style->pad/2U);
		for(size_t index=0;index<count;index++){
			size_t column=index%columns;
			uint32_t current=width+(column<extra?1U:0U);
			gui_rect control={
				x,top+(int32_t)((index/columns)*(height+style->gap)),current,height,
			};
			layout->toolbar_controls[layout->toolbar_count++]=control;
			x+=(int32_t)(current+style->gap);
			if(column+1U==columns)x=layout->toolbar.x+(int32_t)style->pad;
		}
		return;
	}
	for(size_t index=0;index<count;index++){
		uint32_t width=gui_style_button_width(
			style,text_editor_toolbar_control_label(index)
		);
		gui_rect control={
			x,layout->toolbar.y+(int32_t)text_editor_subtract(
				layout->toolbar.height,height
			)/2,width,height,
		};
		if(x<layout->toolbar.x||(int64_t)x+width>right)break;
		layout->toolbar_controls[layout->toolbar_count++]=control;
		x+=(int32_t)(width+style->gap);
	}
}

static void text_editor_layout_context_menu(
	const gui_text_editor*editor,text_editor_layout*layout
){
	uint32_t count=(uint32_t)text_editor_context_menu_control_count();
	uint32_t width=layout->frame.width<TEXT_EDITOR_CONTEXT_MENU_WIDTH?
		layout->frame.width:TEXT_EDITOR_CONTEXT_MENU_WIDTH;
	uint32_t height=count*TEXT_EDITOR_CONTEXT_MENU_ITEM_HEIGHT;
	int64_t right=(int64_t)layout->frame.x+layout->frame.width;
	int64_t bottom=(int64_t)layout->frame.y+layout->frame.height;
	int32_t x=editor->context_menu_x,y=editor->context_menu_y;
	if(!editor->context_menu_visible)return;
	if(height>layout->frame.height)height=layout->frame.height;
	if(x<layout->frame.x||(int64_t)x+width>right)
		x=layout->frame.x+(int32_t)(layout->frame.width-width);
	if(y<layout->frame.y||(int64_t)y+height>bottom)
		y=layout->frame.y+(int32_t)(layout->frame.height-height);
	layout->context_menu=(gui_rect){x,y,width,height};
	for(size_t index=0;index<count;index++){
		gui_rect item={
			x,y+(int32_t)(index*TEXT_EDITOR_CONTEXT_MENU_ITEM_HEIGHT),
			width,TEXT_EDITOR_CONTEXT_MENU_ITEM_HEIGHT,
		};
		if(item.y>=(int64_t)y+height)break;
		if((int64_t)item.y+item.height>(int64_t)y+height)
			item.height=(uint32_t)((int64_t)y+height-item.y);
		layout->context_menu_controls[layout->context_menu_count++]=item;
	}
}

static void text_editor_layout_dialog(
	const gui_text_editor*editor,text_editor_layout*layout
){
	const gui_style*style=gui_style_current();
	uint32_t pad=style->pad,title=style->ui->glyph_height+style->pad;
	uint32_t width=text_editor_subtract(layout->frame.width,pad*4U);
	uint32_t height=title+(uint32_t)style->control*2U+style->gap+pad*2U;
	uint32_t count=editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD||
		editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH?3U:2U;
	uint32_t available,button_width;
	if(width>(uint32_t)style->unit*130U)width=(uint32_t)style->unit*130U;
	if(height+pad*2U>layout->frame.height)
		height=text_editor_subtract(layout->frame.height,pad*2U);
	layout->dialog=(gui_rect){
		layout->frame.x+(int32_t)((layout->frame.width-width)/2U),
		layout->frame.y+(int32_t)((layout->frame.height-height)/2U),width,height,
	};
	layout->dialog_field=(gui_rect){
		layout->dialog.x+(int32_t)pad,layout->dialog.y+(int32_t)title,
		text_editor_subtract(width,pad*2U),style->control,
	};
	available=text_editor_subtract(
		width,pad*2U+(uint32_t)style->gap*(count-1U)
	);
	button_width=count?available/count:0;
	if(button_width>(uint32_t)style->unit*24U)button_width=(uint32_t)style->unit*24U;
	layout->dialog_primary=(gui_rect){
		layout->dialog.x+(int32_t)width-(int32_t)(pad+button_width),
		layout->dialog.y+(int32_t)text_editor_subtract(
			height,pad+style->control
		),
		button_width,style->control,
	};
	layout->dialog_cancel=layout->dialog_primary;
	layout->dialog_cancel.x-=
		(int32_t)(button_width+style->gap)*(int32_t)(count-1U);
	if(count==3U){
		layout->dialog_secondary=layout->dialog_primary;
		layout->dialog_secondary.x-=(int32_t)(button_width+style->gap);
	}
}

int text_editor_layout_build(
	const gui_text_editor*editor,const gui_rect*frame,
	const gui_font*font,text_editor_layout*layout
){
	if(!editor||!frame||!font||!layout||!frame->width||!frame->height){
		errno=EINVAL;
		return -1;
	}
	memset(layout,0,sizeof(*layout));
	text_editor_layout_regions(frame,layout);
	text_editor_layout_toolbar(layout);
	text_editor_layout_context_menu(editor,layout);
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_EDIT)
		text_editor_layout_dialog(editor,layout);
	return 0;
}

text_editor_pointer_target text_editor_layout_hit(
	const gui_text_editor*editor,const text_editor_layout*layout,
	int64_t x,int64_t y
){
	if(!editor||!layout)return TEXT_EDITOR_POINTER_NONE;
	if(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT){
		if(editor->context_menu_visible){
			for(size_t index=0;index<layout->context_menu_count;index++)
				if(text_editor_rect_contains(
					&layout->context_menu_controls[index],x,y
				))return (text_editor_pointer_target)(
					TEXT_EDITOR_POINTER_CONTEXT_MENU_BASE+index
				);
			return TEXT_EDITOR_POINTER_NONE;
		}
		for(size_t index=0;index<layout->toolbar_count;index++)
			if(text_editor_rect_contains(&layout->toolbar_controls[index],x,y))
				return (text_editor_pointer_target)(TEXT_EDITOR_POINTER_TOOLBAR_BASE+index);
		if(text_editor_rect_contains(&layout->body,x,y))return TEXT_EDITOR_POINTER_DOCUMENT;
		return TEXT_EDITOR_POINTER_NONE;
	}
	if(editor->mode!=GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD&&
		text_editor_rect_contains(&layout->dialog_field,x,y))
		return TEXT_EDITOR_POINTER_PROMPT_FIELD;
	if(text_editor_rect_contains(&layout->dialog_primary,x,y))
		return TEXT_EDITOR_POINTER_DIALOG_PRIMARY;
	if((editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD||
		editor->mode==GUI_TEXT_EDITOR_MODE_REPLACE_WITH)&&
		text_editor_rect_contains(&layout->dialog_secondary,x,y))
		return TEXT_EDITOR_POINTER_DIALOG_SECONDARY;
	if(text_editor_rect_contains(&layout->dialog_cancel,x,y))
		return TEXT_EDITOR_POINTER_DIALOG_CANCEL;
	return TEXT_EDITOR_POINTER_NONE;
}
