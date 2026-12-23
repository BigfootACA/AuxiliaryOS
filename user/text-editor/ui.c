/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

/* FontAwesome glyphs the LVGL symbol set has no name for. */
#define EDITOR_ICON_UNDO "\xEF\x83\xA2"
#define EDITOR_ICON_REDO "\xEF\x80\x9E"
#define EDITOR_ICON_SEARCH "\xEF\x80\x82"

typedef struct editor_ctx{
	gui_text_editor editor;
	text_editor_surface surface;
	lv_obj_t*screen;
	lv_obj_t*title;
	lv_obj_t*undo;
	lv_obj_t*redo;
	lv_obj_t*menu;
	lv_obj_t*status;
	lv_obj_t*position;
	aux_lv_dialog*dialog;
	gui_text_editor_mode dialog_mode;
	bool reveal;
	bool sync_pending;
	struct{
		aux_lv_dialog*dialog;
		lv_obj_t*items[8];
		lv_obj_t*close;
		gui_text_editor_action pending_action;
		bool pending_dispatch;
	}menu_state;
}editor_ctx;

static editor_ctx editor_main;

static void editor_sync(void*unused);
static void editor_menu_show(void);

gui_text_editor*editor_model(void){
	return &editor_main.editor;
}

/* Changes are drawn on the next timer pass, outside the event that made them. */
static void editor_schedule(bool reveal){
	editor_main.reveal|=reveal;
	if(editor_main.sync_pending)return;
	editor_main.sync_pending=true;
	lv_async_call(editor_sync,NULL);
}

static void editor_surface_changed(bool reveal,void*opaque){
	(void)opaque;
	editor_schedule(reveal);
}

static void editor_dispatch(gui_text_editor_action action){
	(void)gui_text_editor_dispatch(&editor_main.editor,action,NULL);
	editor_schedule(true);
}

static void editor_action_clicked(lv_event_t*event){
	if(lv_event_get_target(event)==editor_main.menu){
		editor_menu_show();
		return;
	}
	editor_dispatch((gui_text_editor_action)(uintptr_t)lv_event_get_user_data(event));
}

static void editor_menu_item_clicked(lv_event_t*event){
	gui_text_editor_action action=
		(gui_text_editor_action)(uintptr_t)lv_event_get_user_data(event);
	aux_lv_dialog*dialog=editor_main.menu_state.dialog;
	editor_main.menu_state.pending_action=action;
	editor_main.menu_state.pending_dispatch=true;
	if(dialog)(void)aux_lv_dialog_complete(dialog,AUX_LV_DIALOG_ACCEPT);
}

static void editor_menu_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	(void)opaque;
	(void)text;
	editor_main.menu_state.dialog=NULL;
	memset(editor_main.menu_state.items,0,sizeof(editor_main.menu_state.items));
	editor_main.menu_state.close=NULL;
	if(editor_main.surface.obj)lv_group_focus_obj(editor_main.surface.obj);
	if(response==AUX_LV_DIALOG_ACCEPT&&editor_main.menu_state.pending_dispatch){
		gui_text_editor_action action=editor_main.menu_state.pending_action;
		editor_main.menu_state.pending_dispatch=false;
		editor_dispatch(action);
	}else editor_main.menu_state.pending_dispatch=false;
}

static void editor_menu_build(lv_obj_t*content,void*opaque){
	static const struct{
		const char*label;
		gui_text_editor_action action;
	}items[]={
		{"Copy selected",GUI_TEXT_EDITOR_ACTION_COPY},
		{"Cut selected",GUI_TEXT_EDITOR_ACTION_CUT},
		{"Paste",GUI_TEXT_EDITOR_ACTION_PASTE},
		{"Open file",GUI_TEXT_EDITOR_ACTION_OPEN},
		{"New file",GUI_TEXT_EDITOR_ACTION_NEW},
		{"Save",GUI_TEXT_EDITOR_ACTION_SAVE},
		{"Save as",GUI_TEXT_EDITOR_ACTION_SAVE_AS},
		{"Search",GUI_TEXT_EDITOR_ACTION_FIND},
	};
	(void)opaque;
	lv_obj_t*list=lv_obj_create(content);
	lv_obj_remove_style_all(list);
	lv_obj_set_size(list,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	for(size_t i=0;i<sizeof(items)/sizeof(items[0]);i++){
		editor_main.menu_state.items[i]=aux_m3_button(
			list,AUX_M3_BUTTON_TEXT,NULL,_(items[i].label)
		);
		lv_obj_add_event_cb(
			editor_main.menu_state.items[i],editor_menu_item_clicked,LV_EVENT_CLICKED,
			(void*)(uintptr_t)items[i].action
		);
		lv_obj_set_width(editor_main.menu_state.items[i],LV_PCT(100));
		lv_group_add_obj(lv_group_get_default(),editor_main.menu_state.items[i]);
	}
	editor_main.menu_state.close=aux_m3_button(
		content,AUX_M3_BUTTON_TEXT,NULL,_("Close")
	);
	lv_obj_set_width(editor_main.menu_state.close,LV_PCT(100));
	lv_obj_add_event_cb(
		editor_main.menu_state.close,editor_menu_item_clicked,LV_EVENT_CLICKED,
		(void*)(uintptr_t)GUI_TEXT_EDITOR_ACTION_CANCEL
	);
	lv_group_add_obj(lv_group_get_default(),editor_main.menu_state.close);
	lv_group_focus_obj(editor_main.menu_state.items[0]);
}

static void editor_menu_show(void){
	if(editor_main.menu_state.dialog)return;
	editor_main.menu_state.dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(editor_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=_("Menu"),.width=aux_m3_dp(360),
			.build=editor_menu_build,.build_opaque=NULL,
		},editor_menu_done,NULL
	);
}

lv_display_t*editor_menu_display(void){
	return editor_main.menu_state.dialog?
		aux_lv_window_display(aux_lv_dialog_window(editor_main.menu_state.dialog)):NULL;
}

lv_obj_t*editor_menu_button(void){
	return editor_main.menu;
}

lv_display_t*editor_dialog_display(void){
	return editor_main.dialog?
		aux_lv_window_display(aux_lv_dialog_window(editor_main.dialog)):NULL;
}

aux_lv_window*editor_window(void){
	return aux_lv_window_for_display(lv_obj_get_display(editor_main.screen));
}

static void editor_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	text_editor_dialog_control control=TEXT_EDITOR_DIALOG_CANCEL;
	(void)opaque;
	if(response==AUX_LV_DIALOG_ACCEPT)control=TEXT_EDITOR_DIALOG_PRIMARY;
	else if(response==AUX_LV_DIALOG_SECONDARY)control=TEXT_EDITOR_DIALOG_SECONDARY;
	editor_main.dialog=NULL;
	text_editor_answer(&editor_main.editor,control,text);
	editor_schedule(true);
}

/* Prompts are the model's mode; the dialog follows it. */
static void editor_draw_dialog(void){
	gui_text_editor*editor=&editor_main.editor;
	const char*secondary=text_editor_dialog_secondary_label(editor->mode);
	if(editor->mode==editor_main.dialog_mode)return;
	if(editor_main.dialog){
		aux_lv_dialog_close(editor_main.dialog);
		editor_main.dialog=NULL;
	}
	editor_main.dialog_mode=editor->mode;
	if(editor->mode==GUI_TEXT_EDITOR_MODE_EDIT){
		lv_group_focus_obj(editor_main.surface.obj);
		return;
	}
	if(editor->mode==GUI_TEXT_EDITOR_MODE_CONFIRM_DISCARD)
		editor_main.dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(editor_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CONFIRM,.title=_("Save changes?"),
			.message=text_editor_name(editor),
			.cancel_label=_("Cancel"),.accept_label=_("Save"),
			.secondary_label=_("Discard"),
		},editor_dialog_done,NULL
		);
	else{
		editor_main.dialog=aux_lv_dialog_show(
			aux_lv_window_for_display(lv_obj_get_display(editor_main.screen)),
			&(struct aux_lv_dialog_options){
				.kind=AUX_LV_DIALOG_INPUT,
				.title=_(text_editor_prompt_label(editor->mode)),
				.cancel_label=_("Cancel"),
				.accept_label=_(text_editor_dialog_primary_label(editor->mode)),
				.secondary_label=secondary[0]?_(secondary):NULL,
				.initial_text=editor->prompt.text,
			},editor_dialog_done,NULL
		);
	}
}

static void editor_set_enabled(lv_obj_t*button,bool enabled){
	if(enabled)lv_obj_remove_state(button,LV_STATE_DISABLED);
	else lv_obj_add_state(button,LV_STATE_DISABLED);
}

static void editor_sync(void*unused){
	gui_text_editor*editor=&editor_main.editor;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	char text[64];
	(void)unused;
	editor_main.sync_pending=false;
	if(!editor_main.screen)return;
	lv_label_set_text_fmt(
		editor_main.title,"%s%s",text_editor_name(editor),gui_text_editor_modified(editor)?" \xE2\x80\xA2":""
	);
	editor_set_enabled(editor_main.undo,editor->history.index>0);
	editor_set_enabled(editor_main.redo,editor->history.index<editor->history.count);
	if(editor->status[0]){
		lv_label_set_text(editor_main.status,editor->status);
		lv_obj_set_style_text_color(
			editor_main.status,editor->status_code?scheme->error:scheme->on_surface_variant,0
		);
	}else{
		lv_label_set_text(editor_main.status,editor->path[0]?editor->path:"");
		lv_obj_set_style_text_color(editor_main.status,scheme->on_surface_variant,0);
	}
	text_editor_position(editor,text,sizeof(text));
	if(text[0])lv_label_set_text(editor_main.position,text);
	text_editor_surface_refresh(&editor_main.surface,editor_main.reveal);
	editor_main.reveal=false;
	editor_draw_dialog();
	text_editor_surface_sync_ime(&editor_main.surface);
}

/* The icons say nothing to a screen reader: each button is named for what it does. */
static lv_obj_t*editor_bar_action(lv_obj_t*bar,const char*icon,gui_text_editor_action action,const char*name){
	lv_obj_t*button=aux_m3_app_bar_action(bar,icon,NULL);
	aux_m3_app_bar_remove_focus(button);
	lv_obj_add_event_cb(button,editor_action_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)action);
	(void)aux_lv_set_accessible_name(button,_(name));
	return button;
}

void editor_build(lv_obj_t*screen,void*opaque){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*bar,*status,*document;
	(void)opaque;
	editor_main.screen=screen;
	/* A rebuild cleans the screen, but a dialog lives on the top layer. */
	if(editor_main.dialog)aux_lv_dialog_close(editor_main.dialog);
	editor_main.dialog=NULL;
	if(editor_main.menu_state.dialog)aux_lv_dialog_close(editor_main.menu_state.dialog);
	editor_main.menu_state.dialog=NULL;
	editor_main.dialog_mode=GUI_TEXT_EDITOR_MODE_EDIT;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);

	bar=aux_m3_app_bar(screen,NULL,"");
	editor_main.title=aux_m3_app_bar_title(bar);
	(void)editor_bar_action(bar,LV_SYMBOL_FILE,GUI_TEXT_EDITOR_ACTION_NEW,N_("New"));
	(void)editor_bar_action(bar,LV_SYMBOL_DIRECTORY,GUI_TEXT_EDITOR_ACTION_OPEN,N_("Open"));
	(void)editor_bar_action(bar,LV_SYMBOL_SAVE,GUI_TEXT_EDITOR_ACTION_SAVE,N_("Save"));
	(void)editor_bar_action(bar,LV_SYMBOL_EDIT,GUI_TEXT_EDITOR_ACTION_SAVE_AS,N_("Save As"));
	editor_main.undo=editor_bar_action(bar,EDITOR_ICON_UNDO,GUI_TEXT_EDITOR_ACTION_UNDO,N_("Undo"));
	editor_main.redo=editor_bar_action(bar,EDITOR_ICON_REDO,GUI_TEXT_EDITOR_ACTION_REDO,N_("Redo"));
	editor_main.menu=editor_bar_action(bar,LV_SYMBOL_LIST,GUI_TEXT_EDITOR_ACTION_COPY,N_("Menu"));
	lv_obj_add_flag(editor_main.menu,LV_OBJ_FLAG_CLICKABLE);
	lv_group_add_obj(lv_group_get_default(),editor_main.menu);
	(void)editor_bar_action(bar,EDITOR_ICON_SEARCH,GUI_TEXT_EDITOR_ACTION_FIND,N_("Find"));
	(void)editor_bar_action(bar,LV_SYMBOL_SHUFFLE,GUI_TEXT_EDITOR_ACTION_REPLACE,N_("Replace"));

	document=text_editor_surface_create(&editor_main.surface,screen);
	lv_obj_set_width(document,LV_PCT(100));
	lv_obj_set_flex_grow(document,1);

	status=lv_obj_create(screen);
	lv_obj_set_size(status,LV_PCT(100),aux_m3_dp(32));
	lv_obj_set_style_bg_color(status,scheme->surface_container,0);
	lv_obj_set_style_bg_opa(status,LV_OPA_COVER,0);
	lv_obj_set_style_pad_hor(status,aux_m3_dp(16),0);
	lv_obj_set_style_pad_column(status,aux_m3_dp(16),0);
	lv_obj_set_flex_flow(status,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(status,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_remove_flag(status,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(status,LV_OBJ_FLAG_CLICKABLE);
	editor_main.status=aux_m3_text(status,AUX_M3_TEXT_BODY_SMALL,"");
	lv_label_set_long_mode(editor_main.status,LV_LABEL_LONG_DOT);
	lv_obj_set_flex_grow(editor_main.status,1);
	editor_main.position=aux_m3_text(status,AUX_M3_TEXT_BODY_SMALL,"");
	aux_m3_text_set_variant(editor_main.position);
	lv_group_focus_obj(document);
	editor_main.reveal=true;
	editor_sync(NULL);
}

int editor_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	text_editor_surface_event(&editor_main.surface,event);
	if(event->type==WINDOW_EVENT_DESTROYED)return AUX_LV_APP_EVENT_QUIT;
	return editor_main.editor.quit_requested?AUX_LV_APP_EVENT_QUIT:AUX_LV_APP_EVENT_NONE;
}

int editor_open_initial(const char*path){
	return path?text_editor_open_path(&editor_main.editor,path):0;
}

int editor_ui_init(const gui_text_editor_backend_ops*backend,void*opaque,unsigned output){
	memset(&editor_main,0,sizeof(editor_main));
	if(text_editor_surface_init(&editor_main.surface,&editor_main.editor,output)<0)return -1;
	editor_main.surface.changed=editor_surface_changed;
	return gui_text_editor_init(&editor_main.editor,backend,opaque);
}

void editor_ui_destroy(void){
	text_editor_surface_release(&editor_main.surface);
	if(editor_main.menu_state.dialog)aux_lv_dialog_close(editor_main.menu_state.dialog);
	editor_main.menu_state.dialog=NULL;
	if(editor_main.sync_pending)(void)lv_async_call_cancel(editor_sync,NULL);
	editor_main.sync_pending=false;
	editor_main.screen=NULL;
	editor_main.dialog=NULL;
	(void)gui_text_editor_destroy(&editor_main.editor);
}

void editor_sync_now(void){
	if(editor_main.sync_pending)(void)lv_async_call_cancel(editor_sync,NULL);
	editor_sync(NULL);
}
