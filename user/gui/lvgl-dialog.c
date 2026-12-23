/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-dialog.h>
#include<gui/lvgl-fonts.h>
#include<gui/i18n.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdlib.h>
#include<string.h>

#if !defined(HAVE_uint128_t)
static uint64_t aux_lv_dialog_scale(uint64_t value, uint64_t maximum)
{
	uint64_t remainder = 0, result = 0;
	unsigned int bit, input;

	for (bit = 0; bit < 74; bit++) {
		input = bit < 64 ? (value >> (63 - bit)) & 1U : 0;
		result <<= 1;
		if (remainder >= maximum - remainder)
			remainder = remainder * 2 - maximum;
		else
			remainder *= 2;
		remainder += input;
		if (remainder >= maximum) {
			remainder -= maximum;
			result |= 1;
		}
	}
	return result;
}
#endif

struct aux_lv_dialog{
	aux_lv_window*parent;
	aux_lv_window*window;
	lv_obj_t*content;
	lv_obj_t*input;
	lv_obj_t*progress;
	aux_lv_dialog_done_fn done;
	aux_lv_dialog_submit_fn submit;
	void*opaque;
	aux_lv_dialog_destroy_fn destroy;
	void*destroy_opaque;
	bool completed;
	bool completion_pending;
	bool closing;
	bool destroying_window;
	aux_lv_dialog_response response;
};

static void aux_lv_dialog_finish_async(void*opaque);
static void aux_lv_dialog_close_async(void*opaque);

static void aux_lv_dialog_destroy(aux_lv_dialog*dialog){
	aux_lv_dialog_destroy_fn destroy;
	void*opaque;
	if(!dialog)return;
	destroy=dialog->destroy,opaque=dialog->destroy_opaque;
	if(dialog->parent&&aux_lv_window_alive(dialog->parent))
		aux_lv_window_become_default(dialog->parent);
	dialog->closing=true;
	if(dialog->window){
		dialog->destroying_window=true;
		aux_lv_window_destroy(dialog->window);
	}
	free(dialog);
	if(destroy)destroy(opaque);
}

static void aux_lv_dialog_window_destroyed(void*opaque){
	aux_lv_dialog*dialog=opaque;
	aux_lv_dialog_done_fn done;
	aux_lv_dialog_destroy_fn destroy;
	void*callback_opaque,*destroy_opaque;
	if(!dialog||dialog->destroying_window)return;
	(void)lv_async_call_cancel(aux_lv_dialog_finish_async,dialog);
	(void)lv_async_call_cancel(aux_lv_dialog_close_async,dialog);
	if(dialog->parent&&aux_lv_window_alive(dialog->parent))
		aux_lv_window_become_default(dialog->parent);
	done=dialog->closing?NULL:dialog->done,callback_opaque=dialog->opaque;
	destroy=dialog->destroy,destroy_opaque=dialog->destroy_opaque;
	dialog->completed=true,dialog->closing=true;
	dialog->window=NULL,dialog->parent=NULL;
	free(dialog);
	if(done)done(callback_opaque,AUX_LV_DIALOG_CANCEL,NULL);
	if(destroy)destroy(destroy_opaque);
}

static void aux_lv_dialog_close_async(void*opaque){
	aux_lv_dialog_destroy(opaque);
}

static void aux_lv_dialog_finish_async(void*opaque){
	aux_lv_dialog*dialog=opaque;
	char*text=NULL;
	aux_lv_dialog_done_fn done;
	aux_lv_dialog_destroy_fn destroy;
	void*callback_opaque;
	void*destroy_opaque;
	aux_lv_dialog_response response;
	if(!dialog||dialog->completed||!dialog->completion_pending)return;
	if(dialog->response==AUX_LV_DIALOG_ACCEPT&&dialog->submit&&
		!dialog->submit(dialog->opaque)){
		dialog->completion_pending=false;
		return;
	}
	dialog->completed=true;
	response=dialog->response;
	if((response==AUX_LV_DIALOG_ACCEPT||response==AUX_LV_DIALOG_SECONDARY)&&
		dialog->input){
		const char*value=lv_textarea_get_text(dialog->input);
		if(value)text=strdup(value);
	}
	done=dialog->done,callback_opaque=dialog->opaque;
	destroy=dialog->destroy,destroy_opaque=dialog->destroy_opaque;
	dialog->destroy=NULL,dialog->destroy_opaque=NULL;
	aux_lv_dialog_destroy(dialog);
	if(done)done(callback_opaque,response,text);
	if(destroy)destroy(destroy_opaque);
	free(text);
}

static void aux_lv_dialog_finish(
	aux_lv_dialog*dialog,aux_lv_dialog_response response
){
	if(!dialog||dialog->completed||dialog->completion_pending)return;
	dialog->completion_pending=true,dialog->response=response;
	if(lv_async_call(aux_lv_dialog_finish_async,dialog)!=LV_RESULT_OK){
		aux_lv_dialog_finish_async(dialog);
	}
}

static void aux_lv_dialog_action_clicked(lv_event_t*event){
	aux_lv_dialog*dialog=lv_event_get_user_data(event);
	aux_lv_dialog_response response=(aux_lv_dialog_response)(uintptr_t)
		lv_obj_get_user_data(lv_event_get_current_target(event));
	aux_lv_dialog_finish(dialog,response);
}

static void aux_lv_dialog_input_ready(lv_event_t*event){
	aux_lv_dialog*dialog=lv_event_get_user_data(event);
	(void)event;
	aux_lv_dialog_finish(dialog,AUX_LV_DIALOG_ACCEPT);
}

static void aux_lv_dialog_observe(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	aux_lv_dialog*dialog=opaque;
	if(!dialog||!event)return;
	if(event->type==WINDOW_EVENT_DESTROYED){
		aux_lv_dialog_finish(dialog,AUX_LV_DIALOG_CANCEL);
		return;
	}
	if (event->type == WINDOW_EVENT_GESTURE &&
	    event->gesture.action == WINDOW_GESTURE_ACTION_BACK_COMMIT) {
		gui_window_client *client = window ? aux_lv_window_client(window) : NULL;

		if (client)
			(void)gui_window_client_complete_back(
				client, client->info.navigation_epoch,
				event->gesture.gesture, event->gesture.revision, true
			);
		aux_lv_dialog_finish(dialog, AUX_LV_DIALOG_CANCEL);
		return;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY||event->input.input_value!=1)return;
	if(event->input.input_code==KEY_ESC||event->input.input_code==KEY_BACK)
		aux_lv_dialog_finish(dialog,AUX_LV_DIALOG_CANCEL);
}

static void aux_lv_dialog_scrim_clicked(lv_event_t *event)
{
	aux_lv_dialog *dialog = lv_event_get_user_data(event);

	if (lv_event_get_target(event) != lv_event_get_current_target(event))
		return;
	aux_lv_dialog_finish(dialog, AUX_LV_DIALOG_CANCEL);
}

lv_obj_t*aux_lv_dialog_content(aux_lv_dialog*dialog){
	return dialog?dialog->content:NULL;
}

lv_obj_t*aux_lv_dialog_input(aux_lv_dialog*dialog){
	return dialog?dialog->input:NULL;
}

aux_lv_window*aux_lv_dialog_window(aux_lv_dialog*dialog){
	return dialog?dialog->window:NULL;
}

lv_obj_t*aux_lv_dialog_action(aux_lv_dialog*dialog,const char*label,bool primary){
	lv_obj_t*footer,*button;
	if(!dialog||dialog->completed||dialog->closing||!label||!label[0]){errno=EINVAL;return NULL;}
	footer=lv_obj_get_child(lv_obj_get_parent(dialog->content),-1);
	button=aux_m3_button(
		footer,primary?AUX_M3_BUTTON_FILLED:AUX_M3_BUTTON_TEXT,NULL,label
	);
	if(!button)return NULL;
	lv_obj_set_size(button,LV_SIZE_CONTENT,aux_m3_dp(48));
	return button;
}

static void aux_lv_dialog_add_action(
	aux_lv_dialog*dialog,const char*label,aux_lv_dialog_response response,
	bool primary
){
	lv_obj_t*button=aux_lv_dialog_action(dialog,label,primary);
	if(!button)return;
	lv_obj_set_user_data(button,(void*)(uintptr_t)response);
	lv_obj_add_event_cb(
		button,aux_lv_dialog_action_clicked,LV_EVENT_CLICKED,dialog
	);
}

static void aux_lv_dialog_set_text(lv_obj_t*parent,const char*text){
	lv_obj_t*label;
	if(!text||!text[0])return;
	label=aux_m3_text(parent,AUX_M3_TEXT_BODY,text);
	lv_label_set_long_mode(label,LV_LABEL_LONG_WRAP);
	lv_obj_set_width(label,LV_PCT(100));
}

static bool aux_lv_dialog_options_valid(const struct aux_lv_dialog_options*options){
	if(!options||options->kind<AUX_LV_DIALOG_MESSAGE||
		options->kind>AUX_LV_DIALOG_CUSTOM)return false;
	if(options->kind==AUX_LV_DIALOG_CUSTOM&&!options->build)return false;
	if(options->kind==AUX_LV_DIALOG_PROGRESS&&options->progress_maximum==0)return false;
	if((options->accept_label&&!options->accept_label[0])||
		(options->cancel_label&&!options->cancel_label[0])||
		(options->secondary_label&&!options->secondary_label[0]))return false;
	return true;
}

aux_lv_dialog*aux_lv_dialog_show(
	aux_lv_window*parent,const struct aux_lv_dialog_options*options,
	aux_lv_dialog_done_fn done,void*opaque
){
	const gui_window_info*info;
	const gui_window_caps*caps;
	struct aux_lv_window_create create;
	aux_lv_dialog*dialog;
	gui_window_client*parent_client;
	lv_display_t*display;
	lv_obj_t*screen,*scrim,*panel,*title,*footer;
	uint32_t width,height,dpi;
	char wm_path[GUI_WINDOW_PATH_MAX];
	if(!parent||!aux_lv_window_alive(parent)||!aux_lv_dialog_options_valid(options)){
		errno=EINVAL;
		return NULL;
	}
	info=&aux_lv_window_client(parent)->info;
	caps=&aux_lv_window_client(parent)->caps;
	parent_client=aux_lv_window_client(parent);
	if(!(dialog=calloc(1,sizeof(*dialog))))return NULL;
	dialog->parent=parent,dialog->done=done,dialog->opaque=opaque;
	dialog->submit=options->submit;
	dialog->destroy=options->destroy;
	dialog->destroy_opaque=options->destroy_opaque;
	width=info->width,height=info->height,dpi=shell_prefs_ui_dpi();
	if(!width||!height){errno=EINVAL;goto fail;}
	create=(struct aux_lv_window_create){
		.output=caps->output_index,
		.x=info->x,
		.y=info->y,
		.width=width,
		.height=height,
		.dpi=dpi,
		.title=options->title?options->title:"Dialog",
		.decorated=false,
		.disable_cursor=true,
		.transparent=true,
			.monitor_ui=aux_lv_window_ui_monitor(parent),
		.partial_flush=true,
		.start_hidden=true,
		.secure_input=options->secure_input||
			options->kind==AUX_LV_DIALOG_CONFIRM||
			options->kind==AUX_LV_DIALOG_INPUT,
		.event_observer=aux_lv_dialog_observe,
		.event_opaque=dialog,
		.ops=gui_window_client_poll_fd(parent_client)<0?parent_client->ops:NULL,
		.ops_opaque=parent_client->opaque,
	};
	if(!(dialog->window=aux_lv_window_create(&create)))goto fail;
	if(aux_lv_window_set_destroy_observer(
		dialog->window,aux_lv_dialog_window_destroyed,dialog
	)<0)goto fail;
	display=aux_lv_window_display(dialog->window);
	lv_display_set_theme(display,lv_display_get_theme(aux_lv_window_display(parent)));
	screen=aux_lv_window_screen(dialog->window);
	if(!screen){errno=EINVAL;goto fail;}
	lv_theme_apply(screen);
	aux_lv_fonts_apply(display);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	scrim=lv_obj_create(screen);
	lv_obj_set_size(scrim,LV_PCT(100),LV_PCT(100));
	lv_obj_set_style_bg_color(scrim,lv_color_black(),0);
	lv_obj_set_style_bg_opa(scrim, LV_OPA_50, 0);
	lv_obj_set_style_border_width(scrim,0,0);
	lv_obj_remove_flag(scrim,LV_OBJ_FLAG_SCROLLABLE);
	if (options->cancellable || options->cancel_label ||
	    options->kind == AUX_LV_DIALOG_CONFIRM ||
	    options->kind == AUX_LV_DIALOG_INPUT)
		lv_obj_add_event_cb(scrim, aux_lv_dialog_scrim_clicked,
				    LV_EVENT_CLICKED, dialog);
	panel=aux_m3_card(screen,AUX_M3_CARD_ELEVATED);
	width=options->width?options->width:(uint32_t)aux_m3_dp(400);
	if(width>info->width-(info->width>32U?32U:0U))
		width=info->width>32U?info->width-32U:info->width;
	lv_obj_set_width(panel,(int32_t)width);
	lv_obj_set_style_max_width(panel,LV_PCT(95),0);
	lv_obj_set_style_max_height(panel,LV_PCT(90),0);
	lv_obj_set_flex_flow(panel,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(panel,aux_m3_dp(24),0);
	lv_obj_set_style_pad_row(panel,aux_m3_dp(16),0);
	lv_obj_remove_flag(panel,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_center(panel);
	if(options->title){
		title=aux_m3_text(panel,AUX_M3_TEXT_TITLE,options->title);
		lv_label_set_long_mode(title,LV_LABEL_LONG_WRAP);
		lv_obj_set_width(title,LV_PCT(100));
	}
	aux_lv_dialog_set_text(panel,options->message);
	dialog->content=lv_obj_create(panel);
	lv_obj_set_width(dialog->content,LV_PCT(100));
	lv_obj_set_height(dialog->content,LV_SIZE_CONTENT);
	lv_obj_set_style_max_height(dialog->content,LV_PCT(65),0);
	lv_obj_set_scroll_dir(dialog->content,LV_DIR_VER);
	lv_obj_set_scrollbar_mode(dialog->content,LV_SCROLLBAR_MODE_AUTO);
	lv_obj_set_style_pad_all(dialog->content,0,0);
	lv_obj_set_style_border_width(dialog->content,0,0);
	lv_obj_set_style_bg_opa(dialog->content,LV_OPA_TRANSP,0);
	lv_obj_set_flex_flow(dialog->content,LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(dialog->content,LV_OBJ_FLAG_CLICKABLE);
	if(options->kind==AUX_LV_DIALOG_INPUT){
		dialog->input=lv_textarea_create(dialog->content);
		lv_textarea_set_one_line(dialog->input,true);
		lv_obj_set_size(dialog->input,LV_PCT(100),aux_m3_dp(48));
		if(options->initial_text)lv_textarea_set_text(dialog->input,options->initial_text);
		lv_obj_add_event_cb(
			dialog->input,aux_lv_dialog_input_ready,LV_EVENT_READY,dialog
		);
	}
	if(options->kind==AUX_LV_DIALOG_PROGRESS){
		dialog->progress=lv_bar_create(dialog->content);
		lv_obj_set_size(dialog->progress,LV_PCT(100),aux_m3_dp(8));
		lv_bar_set_range(dialog->progress,0,1000);
		(void)aux_lv_dialog_set_progress(
			dialog,options->progress,options->progress_maximum
		);
	}
	if(options->kind==AUX_LV_DIALOG_CUSTOM)
		options->build(dialog->content,options->build_opaque);
	footer=lv_obj_create(panel);
	lv_obj_set_size(footer,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(footer,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(footer,aux_m3_dp(8),0);
	lv_obj_set_style_pad_row(footer, aux_m3_dp(6), 0);
	lv_obj_set_style_pad_all(footer,0,0);
	lv_obj_set_style_border_width(footer,0,0);
	lv_obj_set_style_bg_opa(footer,LV_OPA_TRANSP,0);
	lv_obj_remove_flag(footer,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
	if(options->cancel_label)
		aux_lv_dialog_add_action(dialog,options->cancel_label,AUX_LV_DIALOG_CANCEL,false);
	else if(options->cancellable||options->kind==AUX_LV_DIALOG_CONFIRM||
		options->kind==AUX_LV_DIALOG_INPUT)
		aux_lv_dialog_add_action(dialog,_("Cancel"),AUX_LV_DIALOG_CANCEL,false);
	if(options->secondary_label)
		aux_lv_dialog_add_action(
			dialog,options->secondary_label,AUX_LV_DIALOG_SECONDARY,false
		);
	if(options->accept_label||options->kind==AUX_LV_DIALOG_MESSAGE||
		options->kind==AUX_LV_DIALOG_CONFIRM||options->kind==AUX_LV_DIALOG_ERROR||
		options->kind==AUX_LV_DIALOG_INPUT){
		const char*label=options->accept_label?:
			(options->kind==AUX_LV_DIALOG_CONFIRM?_("Confirm"):_("OK"));
		aux_lv_dialog_add_action(dialog,label,AUX_LV_DIALOG_ACCEPT,true);
		if(options->kind==AUX_LV_DIALOG_ERROR){
			lv_obj_t*button=lv_obj_get_child(footer,-1);
			const aux_m3_scheme*scheme=aux_m3_scheme_current();
			if(button&&scheme){
				lv_obj_set_style_bg_color(button,scheme->error,0);
				lv_obj_set_style_text_color(button,scheme->on_error,0);
			}
		}
	}
	if(dialog->input)lv_group_focus_obj(dialog->input);
	else{
		lv_obj_t*button=lv_obj_get_child(footer,-1);
		if(button)lv_group_focus_obj(button);
	}
	if(gui_window_client_poll_fd(parent_client)>=0&&
		gui_wm_client_path(caps->output_index,wm_path,sizeof(wm_path))<0)goto fail;
	if(aux_lv_window_set_transient(dialog->window,parent,true)<0)goto fail;
	aux_lv_window_set_refresh(dialog->window,true);
	if(aux_lv_window_present_full(dialog->window)<0)goto fail;
	if(gui_window_client_poll_fd(parent_client)>=0&&
		gui_wm_client_activate(wm_path,aux_lv_window_id(dialog->window),0)<0)goto fail;
	aux_lv_window_become_default(dialog->window);
	return dialog;
fail:
	{
		int saved=errno;
		if(dialog)dialog->destroy=NULL,dialog->destroy_opaque=NULL;
		if(dialog->window)aux_lv_dialog_destroy(dialog);
		else free(dialog);
		errno=saved;
		return NULL;
	}
}

int aux_lv_dialog_set_progress(
	aux_lv_dialog*dialog,uint64_t progress,uint64_t maximum
){
	uint64_t scaled;
	if(!dialog||!dialog->progress||!maximum){errno=EINVAL;return -1;}
	if(progress>maximum)progress=maximum;
	if(progress>=maximum)scaled=1000U;
#if defined(HAVE_uint128_t)
	else scaled=(uint64_t)(((__uint128_t)progress*1000U)/maximum);
#else
	else
		scaled = aux_lv_dialog_scale(progress, maximum);
#endif
	lv_bar_set_value(dialog->progress,(int32_t)scaled,LV_ANIM_OFF);
	return 0;
}

void aux_lv_dialog_close(aux_lv_dialog*dialog){
	if(!dialog||dialog->completed||dialog->closing)return;
	dialog->completed=true,dialog->closing=true;
	(void)lv_async_call_cancel(aux_lv_dialog_finish_async,dialog);
	if(lv_async_call(aux_lv_dialog_close_async,dialog)!=LV_RESULT_OK)
		aux_lv_dialog_close_async(dialog);
}

int aux_lv_dialog_complete(aux_lv_dialog*dialog,aux_lv_dialog_response response){
	if(!dialog||dialog->completed||dialog->closing||
		response<AUX_LV_DIALOG_CANCEL||response>AUX_LV_DIALOG_SECONDARY){errno=EINVAL;return -1;}
	aux_lv_dialog_finish(dialog,response);
	return 0;
}
