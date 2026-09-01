/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<errno.h>
#include<string.h>

static uint64_t calculator_accessibility_button_id(uint32_t index){
	return CALCULATOR_ACCESSIBILITY_BUTTON_BASE+index;
}

static int calculator_accessibility_add(
	calculator_app*app,const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&app->accessibility_tree,node);
}

int calculator_accessibility_build(calculator_app*app){
	gui_accessibility_node node;
	if(!app||!app->window_alive||!gui_canvas_valid(&app->canvas)){errno=EINVAL;return -1;}
	if(gui_accessibility_tree_init(
		&app->accessibility_tree,app->accessibility_nodes,
		CALCULATOR_ACCESSIBILITY_NODE_COUNT
	)<0)return -1;
	node=(gui_accessibility_node){
		.id=CALCULATOR_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,app->canvas.width,app->canvas.height},
		.name="Calculator",
		.name_length=sizeof("Calculator")-1,
	};
	if(calculator_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=CALCULATOR_ACCESSIBILITY_WINDOW_ID,
		.parent_id=CALCULATOR_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,app->canvas.width,app->canvas.height},
		.name="Calculator",
		.name_length=sizeof("Calculator")-1,
	};
	if(calculator_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=CALCULATOR_ACCESSIBILITY_READOUT_ID,
		.parent_id=CALCULATOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=app->layout.readout,
		.name="Readout",
		.name_length=sizeof("Readout")-1,
	};
	if(calculator_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=CALCULATOR_ACCESSIBILITY_DISPLAY_ID,
		.parent_id=CALCULATOR_ACCESSIBILITY_READOUT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=app->layout.display,
		.name="Display",
		.name_length=sizeof("Display")-1,
		.value=app->model.display,
		.value_length=strlen(app->model.display),
		.description=calculator_model_history(&app->model),
		.description_length=app->model.history_length,
	};
	if(calculator_accessibility_add(app,&node)<0)return -1;
	for(uint32_t index=0;index<CALCULATOR_BUTTON_COUNT;index++){
		if(gui_accessibility_from_control(
			&app->controls[index],calculator_accessibility_button_id(index),
			CALCULATOR_ACCESSIBILITY_WINDOW_ID,&node
		)<0)return -1;
		node.name=calculator_buttons[index].accessible_name;
		node.name_length=strlen(node.name);
		node.frame=app->layout.buttons[index];
		if(app->accessibility_focused_button==index)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(calculator_accessibility_add(app,&node)<0)return -1;
	}
	return 0;
}

int calculator_accessibility_publish(calculator_app*app){
	uint64_t generation;
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(!(app->window.caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(calculator_accessibility_build(app)<0)return -1;
	if(gui_window_client_accessibility_set(
		&app->window,&app->accessibility_tree,&generation
	)<0)return -1;
	return 0;
}

int calculator_accessibility_handle_event(
	calculator_app*app,const struct window_event*event
){
	uint64_t first=CALCULATOR_ACCESSIBILITY_BUTTON_BASE;
	uint64_t last=first+CALCULATOR_BUTTON_COUNT;
	uint64_t id;
	uint32_t index;
	if(!app||!event||event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	id=event->accessibility.node_id;
	if(id<first||id>=last){errno=ENOENT;return -1;}
	index=(uint32_t)(id-first);
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		app->accessibility_focused_button=(uint32_t)index;
		app->focused=true;
		app->model.dirty=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
		app->accessibility_focused_button=(uint32_t)index;
		app->focused=true;
		if(calculator_model_apply(
			&app->model,calculator_buttons[index].action
		)<0)return -1;
		app->model.dirty=true;
		return 1;
	}
	errno=ENOTSUP;
	return -1;
}
