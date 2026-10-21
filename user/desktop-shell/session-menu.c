/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session-menu.h"
#include<gui/i18n.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<string.h>

#define SHELL_SESSION_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define SHELL_SESSION_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define SHELL_SESSION_ACCESSIBILITY_DIALOG_ID UINT64_C(3)
#define SHELL_SESSION_ACCESSIBILITY_ACTION_BASE UINT64_C(16)
#define SHELL_SESSION_ACCESSIBILITY_CONFIRM_ID UINT64_C(32)
#define SHELL_SESSION_ACCESSIBILITY_CANCEL_ID UINT64_C(33)

static const char*shell_session_action_name(shell_session_action action){
	switch(action){
	case SHELL_SESSION_ACTION_LOCK:return gui_i18n_tr("Lock");
	case SHELL_SESSION_ACTION_BOOT_MENU:return gui_i18n_tr("Boot Menu");
	case SHELL_SESSION_ACTION_LOGOUT:return gui_i18n_tr("Log Out");
	case SHELL_SESSION_ACTION_RESTART:return gui_i18n_tr("Restart");
	case SHELL_SESSION_ACTION_POWER_OFF:return gui_i18n_tr("Power Off");
	default:return "";
	}
}

static const char*shell_session_action_prompt(shell_session_action action){
	switch(action){
	case SHELL_SESSION_ACTION_LOGOUT:return gui_i18n_tr("End this desktop session?");
	case SHELL_SESSION_ACTION_RESTART:return gui_i18n_tr("Restart the system?");
	case SHELL_SESSION_ACTION_POWER_OFF:return gui_i18n_tr("Power off the system?");
	default:return gui_i18n_tr("Choose an action");
	}
}

static gui_rect shell_session_object_rect(lv_obj_t*object){
	lv_area_t area;
	if(!object||lv_obj_has_flag(object,LV_OBJ_FLAG_HIDDEN))return (gui_rect){0};
	lv_obj_get_coords(object,&area);
	if(area.x2<area.x1||area.y2<area.y1)return (gui_rect){0};
	return (gui_rect){
		.x=area.x1,
		.y=area.y1,
		.width=(uint32_t)((int64_t)area.x2-area.x1+1),
		.height=(uint32_t)((int64_t)area.y2-area.y1+1),
	};
}

static int shell_session_accessibility_add(
	shell_session_menu*menu,uint64_t id,uint64_t parent,
	gui_accessibility_role role,gui_rect frame,const char*name,uint32_t actions
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=parent,
		.role=role,
		.actions=actions,
		.frame=frame,
		.name=name,
		.name_length=name?strlen(name):0,
	};
	if(menu->focused_id==id)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	return gui_accessibility_upsert(&menu->accessibility,&node);
}

static int shell_session_accessibility_publish(shell_session_menu*menu){
	gui_window_client*client;
	struct window_ioctl_info info;
	const uint32_t activate=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	if(!menu||!menu->window||!menu->active)return 0;
	client=aux_lv_window_client(menu->window);
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	lv_obj_update_layout(menu->root);
	if(gui_window_client_get_info(client,&info)<0||gui_accessibility_tree_init(
		&menu->accessibility,menu->accessibility_nodes,
		sizeof(menu->accessibility_nodes)/sizeof(menu->accessibility_nodes[0])
	)<0)return -1;
	if(shell_session_accessibility_add(
		menu,SHELL_SESSION_ACCESSIBILITY_ROOT_ID,GUI_ACCESSIBILITY_ID_NONE,
		GUI_ACCESSIBILITY_ROLE_APPLICATION,(gui_rect){0,0,info.width,info.height},
		"Desktop Shell",0
	)<0||shell_session_accessibility_add(
		menu,SHELL_SESSION_ACCESSIBILITY_WINDOW_ID,SHELL_SESSION_ACCESSIBILITY_ROOT_ID,
		GUI_ACCESSIBILITY_ROLE_WINDOW,(gui_rect){0,0,info.width,info.height},
		"Session",0
	)<0||shell_session_accessibility_add(
		menu,SHELL_SESSION_ACCESSIBILITY_DIALOG_ID,SHELL_SESSION_ACCESSIBILITY_WINDOW_ID,
		GUI_ACCESSIBILITY_ROLE_DIALOG,shell_session_object_rect(menu->panel),
		menu->pending==SHELL_SESSION_ACTION_NONE?"Session":
			shell_session_action_name(menu->pending),0
	)<0)return -1;
	if(menu->pending==SHELL_SESSION_ACTION_NONE){
		for(shell_session_action action=SHELL_SESSION_ACTION_LOCK;
			action<SHELL_SESSION_ACTION_COUNT;action++)
			if(shell_session_accessibility_add(
				menu,SHELL_SESSION_ACCESSIBILITY_ACTION_BASE+(uint64_t)action,
				SHELL_SESSION_ACCESSIBILITY_DIALOG_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
				shell_session_object_rect(menu->option_buttons[action-1]),
				shell_session_action_name(action),activate
			)<0)return -1;
	}else if(shell_session_accessibility_add(
		menu,SHELL_SESSION_ACCESSIBILITY_CONFIRM_ID,SHELL_SESSION_ACCESSIBILITY_DIALOG_ID,
		GUI_ACCESSIBILITY_ROLE_BUTTON,shell_session_object_rect(menu->confirm_button),
		gui_i18n_tr("Confirm"),activate
	)<0)return -1;
	if(shell_session_accessibility_add(
		menu,SHELL_SESSION_ACCESSIBILITY_CANCEL_ID,SHELL_SESSION_ACCESSIBILITY_DIALOG_ID,
		GUI_ACCESSIBILITY_ROLE_BUTTON,shell_session_object_rect(menu->cancel_button),
		menu->pending==SHELL_SESSION_ACTION_NONE?gui_i18n_tr("Cancel"):gui_i18n_tr("Back"),activate
	)<0)return -1;
	menu->accessibility.focused_id=menu->focused_id;
	return gui_window_client_accessibility_set(
		client,&menu->accessibility,&menu->accessibility_generation
	);
}

static int shell_session_menu_present(shell_session_menu*menu){
	if(!menu||!menu->window){errno=EINVAL;return -1;}
	aux_lv_tick(16);
	aux_lv_timer_handler();
	if(shell_session_accessibility_publish(menu)<0)return -1;
	return aux_lv_window_present(menu->window);
}

static void shell_session_menu_update(shell_session_menu*menu){
	bool confirming;
	if(!menu||!menu->root)return;
	confirming=menu->pending!=SHELL_SESSION_ACTION_NONE;
	lv_label_set_text(
		menu->title,confirming?shell_session_action_name(menu->pending):gui_i18n_tr("Session")
	);
	lv_label_set_text(menu->message,shell_session_action_prompt(menu->pending));
	for(size_t index=0;index<SHELL_SESSION_ACTION_COUNT-1;index++){
		if(confirming)lv_obj_add_flag(menu->option_buttons[index],LV_OBJ_FLAG_HIDDEN);
		else lv_obj_clear_flag(menu->option_buttons[index],LV_OBJ_FLAG_HIDDEN);
	}
	if(confirming)lv_obj_clear_flag(menu->confirm_button,LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(menu->confirm_button,LV_OBJ_FLAG_HIDDEN);
	{
		lv_obj_t*label=lv_obj_get_child(menu->cancel_button,0);
		if(label)lv_label_set_text(label,confirming?gui_i18n_tr("Back"):gui_i18n_tr("Cancel"));
	}
}

int shell_session_menu_select(shell_session_menu*menu,shell_session_action action){
	if(!menu||!menu->active||action<=SHELL_SESSION_ACTION_NONE||
		action>=SHELL_SESSION_ACTION_COUNT){errno=EINVAL;return -1;}
	if(action<SHELL_SESSION_ACTION_LOGOUT){
		if(menu->handler(menu->handler_opaque,action)<0)return -1;
		shell_session_menu_hide(menu);
		return 0;
	}
	menu->pending=action;
	menu->focused_id=SHELL_SESSION_ACCESSIBILITY_CONFIRM_ID;
	shell_session_menu_update(menu);
	lv_group_focus_obj(menu->confirm_button);
	return shell_session_menu_present(menu);
}

int shell_session_menu_confirm(shell_session_menu*menu){
	if(!menu||!menu->active||menu->pending<SHELL_SESSION_ACTION_LOGOUT||
		menu->pending>=SHELL_SESSION_ACTION_COUNT){errno=EINVAL;return -1;}
	if(menu->handler(menu->handler_opaque,menu->pending)<0){
		lv_label_set_text(menu->message,strerror(errno));
		(void)shell_session_menu_present(menu);
		return -1;
	}
	shell_session_menu_hide(menu);
	return 0;
}

void shell_session_menu_cancel(shell_session_menu*menu){
	if(!menu||!menu->active)return;
	if(menu->pending!=SHELL_SESSION_ACTION_NONE){
		menu->pending=SHELL_SESSION_ACTION_NONE;
		menu->focused_id=SHELL_SESSION_ACCESSIBILITY_ACTION_BASE+SHELL_SESSION_ACTION_LOCK;
		shell_session_menu_update(menu);
		lv_group_focus_obj(menu->option_buttons[0]);
		(void)shell_session_menu_present(menu);
		return;
	}
	shell_session_menu_hide(menu);
}

static void shell_session_option_clicked(lv_event_t*event){
	shell_session_menu*menu=lv_event_get_user_data(event);
	shell_session_action action=(shell_session_action)(uintptr_t)
		lv_obj_get_user_data(lv_event_get_target(event));
	(void)shell_session_menu_select(menu,action);
}

static void shell_session_confirm_clicked(lv_event_t*event){
	(void)shell_session_menu_confirm(lv_event_get_user_data(event));
}

static void shell_session_cancel_clicked(lv_event_t*event){
	shell_session_menu_cancel(lv_event_get_user_data(event));
}

static lv_obj_t*shell_session_button(
	shell_session_menu*menu,const char*text,shell_session_action action,
	lv_event_cb_t callback
){
	lv_obj_t*button=lv_button_create(menu->panel);
	lv_obj_t*label=lv_label_create(button);
	lv_obj_set_width(button,LV_PCT(100));
	lv_obj_set_height(button,44);
	lv_obj_set_style_radius(button,6,0);
	lv_obj_set_style_bg_color(button,lv_color_hex(0x343c49),0);
	lv_obj_set_style_bg_color(button,lv_color_hex(0x1976d2),LV_STATE_PRESSED);
	lv_obj_set_user_data(button,(void*)(uintptr_t)action);
	lv_label_set_text(label,text);
	lv_obj_center(label);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,menu);
	return button;
}

static void shell_session_menu_build(shell_session_menu*menu){
	lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(menu->window);
	menu->root=screen;
	lv_obj_clean(screen);
	/* Dim the desktop behind the dialog instead of hiding it. */
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x10141a),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_70,0);
	menu->panel=lv_obj_create(screen);
	lv_obj_set_size(menu->panel,360,LV_SIZE_CONTENT);
	lv_obj_set_style_max_width(menu->panel,LV_PCT(90),0);
	lv_obj_set_style_max_height(menu->panel,LV_PCT(90),0);
	lv_obj_set_style_bg_color(menu->panel,lv_color_hex(0x1b2028),0);
	lv_obj_set_style_bg_opa(menu->panel,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(menu->panel,1,0);
	lv_obj_set_style_border_color(menu->panel,lv_color_hex(0x566171),0);
	lv_obj_set_style_radius(menu->panel,8,0);
	lv_obj_set_style_pad_all(menu->panel,16,0);
	lv_obj_set_style_pad_row(menu->panel,8,0);
	lv_obj_set_flex_flow(menu->panel,LV_FLEX_FLOW_COLUMN);
	lv_obj_center(menu->panel);
	menu->title=lv_label_create(menu->panel);
	lv_label_set_text(menu->title,gui_i18n_tr("Session"));
	lv_obj_set_style_text_color(menu->title,lv_color_hex(0xffffff),0);
	menu->message=lv_label_create(menu->panel);
	lv_label_set_text(menu->message,gui_i18n_tr("Choose an action"));
	lv_label_set_long_mode(menu->message,LV_LABEL_LONG_WRAP);
	lv_obj_set_width(menu->message,LV_PCT(100));
	lv_obj_set_style_text_color(menu->message,lv_color_hex(0xb8c0cc),0);
	for(shell_session_action action=SHELL_SESSION_ACTION_LOCK;
		action<SHELL_SESSION_ACTION_COUNT;action++)
		menu->option_buttons[action-1]=shell_session_button(
			menu,shell_session_action_name(action),action,shell_session_option_clicked
		);
	menu->confirm_button=shell_session_button(
		menu,gui_i18n_tr("Confirm"),SHELL_SESSION_ACTION_NONE,
		shell_session_confirm_clicked
	);
	menu->cancel_button=shell_session_button(
		menu,gui_i18n_tr("Cancel"),SHELL_SESSION_ACTION_NONE,
		shell_session_cancel_clicked
	);
	shell_session_menu_update(menu);
}

static void shell_session_window_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	shell_session_menu*menu=opaque;
	uint64_t id;
	(void)window;
	if(!menu||!event)return;
	if(menu->activity_handler)menu->activity_handler(menu->handler_opaque,event);
	if(event->type==WINDOW_EVENT_DESTROYED){menu->active=false;return;}
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_value==1&&
		(event->input.input_code==KEY_ESC||event->input.input_code==KEY_BACK)){
		shell_session_menu_cancel(menu);
		return;
	}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION||
		event->version!=WINDOW_ABI_VERSION)return;
	if(event->accessibility.snapshot_generation!=menu->accessibility_generation)return;
	id=event->accessibility.node_id;
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		menu->focused_id=id;
		(void)shell_session_accessibility_publish(menu);
		return;
	}
	if(event->accessibility.action!=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE)return;
	if(id>SHELL_SESSION_ACCESSIBILITY_ACTION_BASE&&
		id<SHELL_SESSION_ACCESSIBILITY_ACTION_BASE+SHELL_SESSION_ACTION_COUNT){
		(void)shell_session_menu_select(
			menu,(shell_session_action)(id-SHELL_SESSION_ACCESSIBILITY_ACTION_BASE)
		);
	}else if(id==SHELL_SESSION_ACCESSIBILITY_CONFIRM_ID)
		(void)shell_session_menu_confirm(menu);
	else if(id==SHELL_SESSION_ACCESSIBILITY_CANCEL_ID)shell_session_menu_cancel(menu);
}

int shell_session_menu_open(
	shell_session_menu*menu,unsigned output,uint32_t dpi,
	shell_session_action_handler handler,
	shell_session_activity_handler activity_handler,void*opaque
){
	struct aux_lv_window_create options;
	struct window_ioctl_caps caps;
	gui_window_client probe;
	if(!menu||!handler){errno=EINVAL;return -1;}
	memset(menu,0,sizeof(*menu));
	menu->output=output,menu->dpi=dpi?:96,menu->handler=handler;
	menu->activity_handler=activity_handler;
	menu->handler_opaque=opaque;
	gui_window_client_init(&probe);
	if(gui_window_client_open(&probe,output,true)<0)return -1;
	if(gui_window_client_get_caps(&probe,&caps)<0){
		int saved=errno;
		(void)gui_window_client_close(&probe);
		errno=saved;
		return -1;
	}
	(void)gui_window_client_close(&probe);
	if(!caps.width||!caps.height){errno=ENOSPC;return -1;}
	options=(struct aux_lv_window_create){
		.output=output,
		.x=0,
		.y=0,
		.width=caps.width,
		.height=caps.height,
		.dpi=menu->dpi,
		.title="Session",
		.decorated=false,
		.transparent=true,
		.event_observer=shell_session_window_event,
		.event_opaque=menu,
	};
	menu->window=aux_lv_window_create(&options);
	if(!menu->window)return -1;
	shell_session_menu_build(menu);
	if(gui_window_client_set_visible(
		aux_lv_window_client(menu->window),false,++menu->cookie
	)<0){shell_session_menu_close(menu);return -1;}
	aux_lv_window_set_refresh(menu->window,false);
	return 0;
}

void shell_session_menu_close(shell_session_menu*menu){
	if(!menu)return;
	if(menu->window)aux_lv_window_destroy(menu->window);
	memset(menu,0,sizeof(*menu));
}

int shell_session_menu_show(shell_session_menu*menu){
	if(!menu||!menu->window){errno=EINVAL;return -1;}
	menu->active=true,menu->pending=SHELL_SESSION_ACTION_NONE;
	menu->focused_id=SHELL_SESSION_ACCESSIBILITY_ACTION_BASE+SHELL_SESSION_ACTION_LOCK;
	shell_session_menu_update(menu);
	lv_group_focus_obj(menu->option_buttons[0]);
	if(gui_window_client_set_visible(
		aux_lv_window_client(menu->window),true,++menu->cookie
	)<0)goto fail;
	if(aux_lv_window_client(menu->window)->caps.features&WINDOW_FEATURE_RESTACK)
		if(gui_window_client_restack(
			aux_lv_window_client(menu->window),WINDOW_RESTACK_RAISE,++menu->cookie
		)<0)goto fail;
	aux_lv_window_set_refresh(menu->window,true);
	aux_lv_window_become_default(menu->window);
	return shell_session_menu_present(menu);
fail:
	menu->active=false;
	(void)gui_window_client_set_visible(
		aux_lv_window_client(menu->window),false,++menu->cookie
	);
	aux_lv_window_set_refresh(menu->window,false);
	return -1;
}

void shell_session_menu_hide(shell_session_menu*menu){
	if(!menu||!menu->window)return;
	menu->active=false,menu->pending=SHELL_SESSION_ACTION_NONE;
	menu->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	menu->accessibility_generation=0;
	(void)gui_window_client_set_visible(
		aux_lv_window_client(menu->window),false,++menu->cookie
	);
	if(aux_lv_window_client(menu->window)->caps.features&WINDOW_FEATURE_RESTACK)
		(void)gui_window_client_restack(
			aux_lv_window_client(menu->window),WINDOW_RESTACK_LOWER,++menu->cookie
		);
	aux_lv_window_set_refresh(menu->window,false);
}

int shell_session_menu_poll(shell_session_menu*menu,int timeout_ms){
	if(!menu||!menu->window||!menu->active)return 0;
	return aux_lv_window_poll(menu->window,timeout_ms);
}

void shell_session_menu_refresh_i18n(shell_session_menu*menu){
	if(!menu||!menu->window)return;
	for(shell_session_action action=SHELL_SESSION_ACTION_LOCK;
		action<SHELL_SESSION_ACTION_COUNT;action++){
		lv_obj_t*label=lv_obj_get_child(menu->option_buttons[action-1],0);
		if(label)lv_label_set_text(label,shell_session_action_name(action));
	}
	{
		lv_obj_t*label=lv_obj_get_child(menu->confirm_button,0);
		if(label)lv_label_set_text(label,gui_i18n_tr("Confirm"));
	}
	shell_session_menu_update(menu);
	if(menu->active)(void)shell_session_menu_present(menu);
}
