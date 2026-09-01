/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define SETTINGS_ACCESSIBILITY_INFORMATION_ROW 26U

static const char*const settings_accessibility_page_names[SETTINGS_PAGE_COUNT]={
	"Display","Input","Network","System",
};

static const char*const settings_accessibility_theme_names[SETTINGS_THEME_COUNT]={
	"Dark","Light","Contrast",
};

static const char*const settings_accessibility_density_names[SETTINGS_DENSITY_COUNT]={
	"Compact","Desktop","Touch",
};

static int settings_accessibility_add(
	settings_app*app,const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&app->accessibility_tree,node);
}

static size_t settings_accessibility_visible_rows(
	const settings_app*app,uint32_t stride
){
	uint32_t top=app->model.theme.padding+42U;
	if(!stride||app->layout.content.height<=top)return 0;
	return (app->layout.content.height-top+stride-1U)/stride;
}

static int settings_accessibility_reserve(settings_app*app){
	gui_accessibility_node*nodes;
	size_t required=16U,visible,capacity;
	if(app->model.page==SETTINGS_PAGE_INPUT){
		visible=settings_accessibility_visible_rows(app,46U);
		required+=app->model.input_source_count<visible?
			app->model.input_source_count:visible;
	}else if(app->model.page==SETTINGS_PAGE_NETWORK){
		visible=settings_accessibility_visible_rows(app,50U);
		required+=app->model.network.count<visible?app->model.network.count:visible;
	}else if(app->model.page==SETTINGS_PAGE_SYSTEM)required+=8U;
	if(required>WINDOW_ACCESSIBILITY_NODE_MAX)required=WINDOW_ACCESSIBILITY_NODE_MAX;
	if(required<=app->accessibility_capacity)return 0;
	capacity=app->accessibility_capacity?:SETTINGS_ACCESSIBILITY_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>WINDOW_ACCESSIBILITY_NODE_MAX/2U){
			capacity=WINDOW_ACCESSIBILITY_NODE_MAX;
			break;
		}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*nodes)){errno=EOVERFLOW;return -1;}
	if(!(nodes=realloc(app->accessibility_nodes,capacity*sizeof(*nodes))))return -1;
	app->accessibility_nodes=nodes,app->accessibility_capacity=capacity;
	return 0;
}

static bool settings_accessibility_page_visible(
	const settings_app*app,settings_page page
){
	return app->model.page==page;
}

static int settings_accessibility_choice(
	settings_app*app,uint64_t id,uint64_t parent,uint32_t hit,
	gui_rect frame,const char*name,bool selected,bool visible
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=parent,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.state=selected?GUI_ACCESSIBILITY_STATE_SELECTED:0,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=frame,
		.name=name,
		.name_length=strlen(name),
	};
	if(!visible)node.state|=GUI_ACCESSIBILITY_STATE_HIDDEN;
	if(visible&&app->accessibility_focused_hit==hit)
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	return settings_accessibility_add(app,&node);
}

static gui_rect settings_accessibility_row(
	const settings_app*app,int32_t y,uint32_t height
){
	uint32_t padding=app->model.theme.padding;
	return (gui_rect){
		app->layout.content.x+(int32_t)padding,y,
		app->layout.content.width>padding*2?
			app->layout.content.width-padding*2:0,height,
	};
}

static int settings_accessibility_read_only(
	settings_app*app,uint64_t id,gui_rect frame,const char*name,
	const char*value,uint32_t state
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=SETTINGS_ACCESSIBILITY_CONTENT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY|state,
		.frame=frame,
		.name=name,
		.name_length=name?strlen(name):0,
		.value=value,
		.value_length=value?strlen(value):0,
	};
	return settings_accessibility_add(app,&node);
}

int settings_accessibility_build(settings_app*app){
	gui_accessibility_node node;
	static const char*const system_names[]={
		"Operating system","Node","Release","Machine",
		"Processor","Logical CPUs","Memory","Memory status",
	};
	const char*system_values[8];
	if(!app||!app->window_alive||!gui_canvas_valid(&app->canvas)){errno=EINVAL;return -1;}
	if(settings_accessibility_reserve(app)<0)return -1;
	if(gui_accessibility_tree_init(
		&app->accessibility_tree,app->accessibility_nodes,
		app->accessibility_capacity
	)<0)return -1;
	node=(gui_accessibility_node){
		.id=SETTINGS_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,app->canvas.width,app->canvas.height},
		.name="Settings",
		.name_length=sizeof("Settings")-1,
	};
	if(settings_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SETTINGS_ACCESSIBILITY_WINDOW_ID,
		.parent_id=SETTINGS_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,app->canvas.width,app->canvas.height},
		.name="Settings",
		.name_length=sizeof("Settings")-1,
	};
	if(settings_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SETTINGS_ACCESSIBILITY_NAVIGATION_ID,
		.parent_id=SETTINGS_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=app->layout.navigation,
		.name="Pages",
		.name_length=sizeof("Pages")-1,
	};
	if(settings_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SETTINGS_ACCESSIBILITY_CONTENT_ID,
		.parent_id=SETTINGS_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=app->layout.content,
		.name="Page content",
		.name_length=sizeof("Page content")-1,
		.value=settings_accessibility_page_names[app->model.page],
		.value_length=strlen(settings_accessibility_page_names[app->model.page]),
	};
	if(settings_accessibility_add(app,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SETTINGS_ACCESSIBILITY_TITLE_ID,
		.parent_id=SETTINGS_ACCESSIBILITY_CONTENT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=(gui_rect){
			app->layout.content.x+(int32_t)app->model.theme.padding,
			app->layout.content.y+(int32_t)app->model.theme.padding,
			app->layout.content.width>app->model.theme.padding*2?
				app->layout.content.width-app->model.theme.padding*2:0,
			app->model.theme.control_height,
		},
		.name=settings_accessibility_page_names[app->model.page],
		.name_length=strlen(settings_accessibility_page_names[app->model.page]),
	};
	if(settings_accessibility_add(app,&node)<0)return -1;
	for(size_t index=0;index<SETTINGS_PAGE_COUNT;index++)
		if(settings_accessibility_choice(
			app,SETTINGS_ACCESSIBILITY_PAGE_BASE+index,
			SETTINGS_ACCESSIBILITY_NAVIGATION_ID,SETTINGS_HIT_PAGE_BASE+index,
			app->layout.page_buttons[index],settings_accessibility_page_names[index],
			app->model.page==index,true
		)<0)return -1;
	for(size_t index=0;index<SETTINGS_THEME_COUNT;index++)
		if(settings_accessibility_choice(
			app,SETTINGS_ACCESSIBILITY_THEME_BASE+index,
			SETTINGS_ACCESSIBILITY_CONTENT_ID,SETTINGS_HIT_THEME_BASE+index,
			app->layout.theme_buttons[index],settings_accessibility_theme_names[index],
			app->model.theme_mode==index,
			settings_accessibility_page_visible(app,SETTINGS_PAGE_DISPLAY)
		)<0)return -1;
	for(size_t index=0;index<SETTINGS_DENSITY_COUNT;index++)
		if(settings_accessibility_choice(
			app,SETTINGS_ACCESSIBILITY_DENSITY_BASE+index,
			SETTINGS_ACCESSIBILITY_CONTENT_ID,SETTINGS_HIT_DENSITY_BASE+index,
			app->layout.density_buttons[index],settings_accessibility_density_names[index],
			app->model.density==index,
			settings_accessibility_page_visible(app,SETTINGS_PAGE_DISPLAY)
		)<0)return -1;
	if(settings_accessibility_choice(
		app,SETTINGS_ACCESSIBILITY_REFRESH_ID,
		SETTINGS_ACCESSIBILITY_CONTENT_ID,SETTINGS_HIT_REFRESH,
		app->layout.refresh_button,"Refresh",false,
		app->model.page==SETTINGS_PAGE_NETWORK||app->model.page==SETTINGS_PAGE_SYSTEM
	)<0)return -1;
	for(size_t index=0;app->model.page==SETTINGS_PAGE_INPUT&&
		index<app->model.input_source_count&&
		index<settings_accessibility_visible_rows(app,46U);index++){
		const settings_input_source*source=&app->model.input_sources[index];
		if(settings_accessibility_read_only(
			app,SETTINGS_ACCESSIBILITY_INPUT_BASE+index,
			settings_accessibility_row(
				app,app->layout.content.y+(int32_t)app->model.theme.padding+42+
					(int32_t)(index*46U),44
			),settings_input_kind_name(source->kind),"Input source",0
		)<0)return -1;
	}
	for(size_t index=0;app->model.page==SETTINGS_PAGE_NETWORK&&
		index<app->model.network.count&&
		index<settings_accessibility_visible_rows(app,50U);index++){
		const settings_network_interface*item=&app->model.network.interfaces[index];
		const char*value;
		value=item->address_valid?item->ipv4:"--";
		if(settings_accessibility_read_only(
			app,SETTINGS_ACCESSIBILITY_NETWORK_BASE+index,
			settings_accessibility_row(
				app,app->layout.content.y+(int32_t)app->model.theme.padding+42+
					(int32_t)(index*50U),48
			),item->name,value,0
		)<0)return -1;
	}
	system_values[0]=app->model.system.sysname;
	system_values[1]=app->model.system.nodename;
	system_values[2]=app->model.system.release;
	system_values[3]=app->model.system.machine;
	system_values[4]=app->model.system.cpu_name[0]?app->model.system.cpu_name:"--";
	system_values[5]=app->model.system.cpu_count?"available":"--";
	system_values[6]=app->model.system.memory_total_kib?"available":"--";
	system_values[7]=app->model.system.memory_available_kib?"available":"--";
	for(size_t index=0;app->model.page==SETTINGS_PAGE_SYSTEM&&index<8;index++)
		if(settings_accessibility_read_only(
			app,SETTINGS_ACCESSIBILITY_SYSTEM_BASE+index,
			settings_accessibility_row(
				app,app->layout.content.y+(int32_t)app->model.theme.padding+42+
					(int32_t)(index*SETTINGS_ACCESSIBILITY_INFORMATION_ROW),26
			),system_names[index],system_values[index],0
		)<0)return -1;
	return 0;
}

int settings_accessibility_publish(settings_app*app){
	uint64_t generation;
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(!(app->window.caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(settings_accessibility_build(app)<0)return -1;
	return gui_window_client_accessibility_set(
		&app->window,&app->accessibility_tree,&generation
	);
}

static int settings_accessibility_hit(
	const settings_app*app,const struct window_event*event,uint32_t*hit
){
	uint64_t id=event->accessibility.node_id;
	if(id>=SETTINGS_ACCESSIBILITY_PAGE_BASE&&
		id<SETTINGS_ACCESSIBILITY_PAGE_BASE+SETTINGS_PAGE_COUNT){
		*hit=SETTINGS_HIT_PAGE_BASE+(uint32_t)(id-SETTINGS_ACCESSIBILITY_PAGE_BASE);
		return 0;
	}
	if(id>=SETTINGS_ACCESSIBILITY_THEME_BASE&&
		id<SETTINGS_ACCESSIBILITY_THEME_BASE+SETTINGS_THEME_COUNT){
		if(app->model.page!=SETTINGS_PAGE_DISPLAY){errno=EACCES;return -1;}
		*hit=SETTINGS_HIT_THEME_BASE+(uint32_t)(id-SETTINGS_ACCESSIBILITY_THEME_BASE);
		return 0;
	}
	if(id>=SETTINGS_ACCESSIBILITY_DENSITY_BASE&&
		id<SETTINGS_ACCESSIBILITY_DENSITY_BASE+SETTINGS_DENSITY_COUNT){
		if(app->model.page!=SETTINGS_PAGE_DISPLAY){errno=EACCES;return -1;}
		*hit=SETTINGS_HIT_DENSITY_BASE+(uint32_t)(id-SETTINGS_ACCESSIBILITY_DENSITY_BASE);
		return 0;
	}
	if(id==SETTINGS_ACCESSIBILITY_REFRESH_ID){
		if(app->model.page!=SETTINGS_PAGE_NETWORK&&app->model.page!=SETTINGS_PAGE_SYSTEM){
			errno=EACCES;
			return -1;
		}
		*hit=SETTINGS_HIT_REFRESH;
		return 0;
	}
	errno=ENOENT;
	return -1;
}

int settings_accessibility_handle_event(
	settings_app*app,const struct window_event*event
){
	uint32_t hit;
	int result;
	if(!app||!event||event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(settings_accessibility_hit(app,event,&hit)<0)return -1;
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		app->accessibility_focused_hit=hit;
		app->model.focused=true,app->model.dirty=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
		app->accessibility_focused_hit=hit;
		app->model.focused=true;
		result=settings_activate_hit(app,hit);
		if(result<0)return -1;
		app->model.dirty=true;
		return 1;
	}
	errno=ENOTSUP;
	return -1;
}
