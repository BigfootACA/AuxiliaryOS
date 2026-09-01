/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"desktop-shell-private.h"
#include"search-query.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static int desktop_shell_accessibility_reserve(
	desktop_shell_accessibility*accessibility,size_t required,size_t desktop_required
){
	gui_accessibility_node*nodes=NULL;
	char(*names)[32]=NULL;
	size_t capacity,name_capacity;
	if(required>WINDOW_ACCESSIBILITY_NODE_MAX){
		errno=EOVERFLOW;
		return -1;
	}
	if(desktop_required>WINDOW_ACCESSIBILITY_NODE_MAX){errno=EOVERFLOW;return -1;}
	capacity=accessibility->capacity?:DESKTOP_SHELL_ACCESSIBILITY_NODE_CAPACITY;
	while(capacity<required){
		if(capacity>WINDOW_ACCESSIBILITY_NODE_MAX/2){capacity=WINDOW_ACCESSIBILITY_NODE_MAX;break;}
		capacity*=2;
	}
	name_capacity=accessibility->desktop_name_capacity?:GUI_DESKTOP_SHELL_INITIAL_DESKTOPS;
	while(name_capacity<desktop_required){
		if(name_capacity>WINDOW_ACCESSIBILITY_NODE_MAX/2){name_capacity=WINDOW_ACCESSIBILITY_NODE_MAX;break;}
		name_capacity*=2;
	}
	if(capacity>accessibility->capacity){
		if(!(nodes=calloc(capacity,sizeof(nodes[0]))))return -1;
	}
	if(name_capacity>accessibility->desktop_name_capacity){
		if(!(names=calloc(name_capacity,sizeof(names[0])))){
			free(nodes);
			return -1;
		}
	}
	if(nodes){
		free(accessibility->nodes);
		accessibility->nodes=nodes,accessibility->capacity=capacity;
	}
	if(names){
		free(accessibility->desktop_names);
		accessibility->desktop_names=names;
		accessibility->desktop_name_capacity=name_capacity;
	}
	return 0;
}

int desktop_shell_accessibility_init(
	desktop_shell_accessibility*accessibility
){
	if(!accessibility){errno=EINVAL;return -1;}
	memset(accessibility,0,sizeof(*accessibility));
	if(desktop_shell_accessibility_reserve(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_NODE_CAPACITY,
		GUI_DESKTOP_SHELL_INITIAL_DESKTOPS
	)<0)return -1;
	accessibility->dirty=true;
	return 0;
}

void desktop_shell_accessibility_destroy(
	desktop_shell_accessibility*accessibility
){
	if(!accessibility)return;
	free(accessibility->nodes);
	free(accessibility->desktop_names);
	memset(accessibility,0,sizeof(*accessibility));
}

static int desktop_shell_accessibility_add(
	desktop_shell_accessibility*accessibility,
	const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&accessibility->tree,node);
}

static uint32_t desktop_shell_accessibility_state(
	desktop_shell_accessibility*accessibility,uint64_t id,
	bool visible,uint32_t state
){
	if(!visible&&accessibility->focused_id==id)
		accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	if(visible&&accessibility->focused_id==id)
		state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(!visible)state|=GUI_ACCESSIBILITY_STATE_HIDDEN;
	return state;
}

static int desktop_shell_accessibility_control(
	desktop_shell_accessibility*accessibility,uint64_t id,uint64_t parent,
	gui_accessibility_role role,gui_rect frame,const char*name,
	const char*value,const char*description,uint32_t state,bool visible,
	bool activate
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=parent,
		.role=role,
		.state=desktop_shell_accessibility_state(accessibility,id,visible,state),
		.actions=visible?GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS):0,
		.frame=frame,
		.name=name,
		.name_length=name?strlen(name):0,
		.value=value,
		.value_length=value?strlen(value):0,
		.description=description,
		.description_length=description?strlen(description):0,
	};
	if(visible&&activate)node.actions|=
		GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE);
	return desktop_shell_accessibility_add(accessibility,&node);
}

static bool desktop_shell_accessibility_app_visible(
	const gui_desktop_shell*shell,size_t index
){
	bool desktop=shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP;
	bool launcher_apps=desktop&&shell->launcher_open;
	bool mobile_home=shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE&&
		shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME;
	if(index>=shell->app_count)return false;
	if(desktop&&!shell->launcher_open)
		return !gui_rect_empty(&shell->layout.desktop_apps[index]);
	return (launcher_apps||mobile_home)&&shell->launcher_match_count&&
		!gui_rect_empty(&shell->layout.apps[index]);
}

static bool desktop_shell_accessibility_task_visible(
	const gui_desktop_shell*shell,size_t index
){
	return index<shell->task_count&&
		!gui_rect_empty(&shell->layout.tasks[index]);
}

static size_t desktop_shell_accessibility_visible_tasks(
	const gui_desktop_shell*shell
){
	size_t count=0;
	for(size_t index=0;index<shell->task_count;index++)
		if(desktop_shell_accessibility_task_visible(shell,index))count++;
	return count;
}

static bool desktop_shell_accessibility_id_index(
	uint64_t id,uint64_t base,size_t count,size_t*index
){
	uint64_t offset;
	if(!count||id<base)return false;
	offset=id-base;
	if(offset>SIZE_MAX||offset>count-1)return false;
	if(index)*index=(size_t)offset;
	return true;
}

int desktop_shell_accessibility_build(
	desktop_shell_accessibility*accessibility,
	const gui_desktop_shell*shell
){
	gui_accessibility_node node;
	const bool desktop=shell&&shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP;
	const bool mobile=shell&&shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE;
	const bool mobile_home=mobile&&shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME;
	const bool mobile_tasks=mobile&&shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS;
	const bool app_list_visible=shell&&((desktop&&shell->launcher_open)||mobile_home);
	const bool desktop_app_list_visible=shell&&desktop&&!shell->launcher_open;
	const bool task_list_visible=shell&&(desktop||mobile_tasks);
	const size_t visible_tasks=shell?desktop_shell_accessibility_visible_tasks(shell):0;
	size_t required;
	if(!accessibility||!shell||!shell->width||!shell->height){errno=EINVAL;return -1;}
	required=22;
	if(shell->desktop_count>SIZE_MAX-required){errno=EOVERFLOW;return -1;}
	required+=shell->desktop_count;
	if(shell->app_count>SIZE_MAX-required){errno=EOVERFLOW;return -1;}
	required+=shell->app_count;
	if(visible_tasks>(SIZE_MAX-required)/2){errno=EOVERFLOW;return -1;}
	required+=visible_tasks*2;
	if(desktop_shell_accessibility_reserve(
		accessibility,required,shell->desktop_count
	)<0)return -1;
	{
		size_t focused_index;
		if(desktop_shell_accessibility_id_index(
			accessibility->focused_id,DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE,
			shell->task_count,&focused_index
		)&&!desktop_shell_accessibility_task_visible(shell,focused_index))
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
		if(desktop_shell_accessibility_id_index(
			accessibility->focused_id,DESKTOP_SHELL_ACCESSIBILITY_TASK_CLOSE_BASE,
			shell->task_count,&focused_index
		)&&(!desktop_shell_accessibility_task_visible(shell,focused_index)||
			shell->tasks[focused_index].close_requested))
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	}
	if(gui_accessibility_tree_init(
		&accessibility->tree,accessibility->nodes,accessibility->capacity
	)<0)return -1;
	(void)snprintf(accessibility->summary,sizeof(accessibility->summary),
		"%zu task%s",shell->task_count,shell->task_count==1?"":"s");
	(void)snprintf(
		accessibility->launcher_page,sizeof(accessibility->launcher_page),
		"%zu of %zu",shell->launcher_page+1U,shell->launcher_page_count?:1U
	);
	node=(gui_accessibility_node){
		.id=DESKTOP_SHELL_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=shell->layout.bounds,
		.name="Desktop Shell",
		.name_length=sizeof("Desktop Shell")-1,
		.value=desktop?"Desktop":"Mobile",
		.value_length=desktop?sizeof("Desktop")-1:sizeof("Mobile")-1,
	};
	if(desktop_shell_accessibility_add(accessibility,&node)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,
		DESKTOP_SHELL_ACCESSIBILITY_ROOT_ID,GUI_ACCESSIBILITY_ROLE_WINDOW,
		shell->layout.bounds,"Desktop Shell",NULL,NULL,0,true,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PANEL_ID,
		DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
		shell->layout.top_panel,"Desktop panel",NULL,NULL,0,desktop,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_DESKTOPS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PANEL_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		shell->layout.top_panel,"Virtual desktops",NULL,NULL,0,desktop,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_ID,
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PANEL_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.launcher,"Applications",NULL,NULL,
		shell->launcher_open?GUI_ACCESSIBILITY_STATE_EXPANDED:0,desktop,true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_CLOCK_ID,
		DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LABEL,
		shell->layout.clock,"Clock",shell->clock[0]?shell->clock:"--:--",
		NULL,GUI_ACCESSIBILITY_STATE_READ_ONLY,true,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		desktop?shell->layout.bottom_panel:shell->layout.workspace,
		"Open windows",accessibility->summary,NULL,0,task_list_visible,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_MOBILE_NAV_ID,
		DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_GROUP,
		shell->layout.bottom_panel,"Navigation",NULL,NULL,0,mobile,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_APPS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP?shell->layout.launcher_popup:
			shell->layout.workspace,"Applications",NULL,NULL,0,app_list_visible,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_APPS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_WINDOW_ID,GUI_ACCESSIBILITY_ROLE_LIST,
		shell->layout.workspace,"Desktop applications",NULL,NULL,0,
		desktop_app_list_visible,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_QUERY_ID,
		DESKTOP_SHELL_ACCESSIBILITY_APPS_ID,GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
		shell->layout.launcher_query,"Application search",
		desktop_shell_search_query_text(shell->launcher_query),
		NULL,0,app_list_visible,false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_PREVIOUS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_APPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.launcher_previous,"Previous application page",NULL,NULL,
		shell->launcher_page?0:GUI_ACCESSIBILITY_STATE_DISABLED,
		app_list_visible&&shell->launcher_page_count>1&&
		!gui_rect_empty(&shell->layout.launcher_previous),true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_PAGE_ID,
		DESKTOP_SHELL_ACCESSIBILITY_APPS_ID,GUI_ACCESSIBILITY_ROLE_LABEL,
		shell->layout.launcher_page_label,"Application page",accessibility->launcher_page,
		NULL,GUI_ACCESSIBILITY_STATE_READ_ONLY,
		app_list_visible&&shell->launcher_page_count>1&&
		!gui_rect_empty(&shell->layout.launcher_page_label),false
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_NEXT_ID,
		DESKTOP_SHELL_ACCESSIBILITY_APPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.launcher_next,"Next application page",NULL,NULL,
		shell->launcher_page+1U<shell->launcher_page_count?
			0:GUI_ACCESSIBILITY_STATE_DISABLED,
		app_list_visible&&shell->launcher_page_count>1&&
		!gui_rect_empty(&shell->layout.launcher_next),true
	)<0)return -1;
	for(size_t index=0;index<shell->desktop_count;index++){
		bool visible=desktop&&!gui_rect_empty(&shell->layout.desktops[index]);
		(void)snprintf(accessibility->desktop_names[index],
			sizeof(accessibility->desktop_names[index]),"Desktop %u",
			shell->desktops[index]+1);
		if(desktop_shell_accessibility_control(
			accessibility,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_BASE+index,
			DESKTOP_SHELL_ACCESSIBILITY_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			shell->layout.desktops[index],accessibility->desktop_names[index],NULL,NULL,
			shell->active_desktop==index?GUI_ACCESSIBILITY_STATE_SELECTED:0,
			visible,true
		)<0)return -1;
	}
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PREVIOUS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.desktop_previous,"Previous desktop page",NULL,NULL,0,
		!gui_rect_empty(&shell->layout.desktop_previous),true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_NEXT_ID,
		DESKTOP_SHELL_ACCESSIBILITY_DESKTOPS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.desktop_next,"Next desktop page",NULL,NULL,0,
		!gui_rect_empty(&shell->layout.desktop_next),true
	)<0)return -1;
	for(size_t index=0;index<shell->app_count;index++){
		bool visible=desktop_shell_accessibility_app_visible(shell,index);
		bool desktop_icon=desktop&&!shell->launcher_open&&
			!gui_rect_empty(&shell->layout.desktop_apps[index]);
		uint64_t parent=desktop_icon?DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_APPS_ID:
			DESKTOP_SHELL_ACCESSIBILITY_APPS_ID;
		gui_rect frame=desktop_icon?shell->layout.desktop_apps[index]:shell->layout.apps[index];
		bool selected=app_list_visible&&shell->launcher_selection<shell->launcher_match_count&&
			shell->launcher_matches[shell->launcher_selection]==index;
		if(desktop_shell_accessibility_control(
			accessibility,DESKTOP_SHELL_ACCESSIBILITY_APP_BASE+index,
			parent,GUI_ACCESSIBILITY_ROLE_LIST_ITEM,frame,shell->apps[index].name,
			NULL,shell->apps[index].command,
			selected?GUI_ACCESSIBILITY_STATE_SELECTED:0,visible,true
		)<0)return -1;
	}
	for(size_t index=0;index<shell->task_count;index++){
		bool visible=desktop_shell_accessibility_task_visible(shell,index);
		uint32_t state=shell->active_task==index?GUI_ACCESSIBILITY_STATE_SELECTED:0;
		if(shell->tasks[index].close_requested)state|=GUI_ACCESSIBILITY_STATE_BUSY;
		if(!visible)continue;
		if(desktop_shell_accessibility_control(
			accessibility,DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE+index,
			DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID,GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			shell->layout.tasks[index],shell->tasks[index].title,NULL,NULL,state,
			visible&&!shell->tasks[index].close_requested,true
		)<0)return -1;
		if(visible){
			if(desktop_shell_accessibility_control(
				accessibility,DESKTOP_SHELL_ACCESSIBILITY_TASK_CLOSE_BASE+index,
				DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE+index,GUI_ACCESSIBILITY_ROLE_BUTTON,
				shell->layout.task_closes[index],"Close",NULL,NULL,
				shell->tasks[index].close_requested?GUI_ACCESSIBILITY_STATE_DISABLED:0,
				!shell->tasks[index].close_requested,true
			)<0)return -1;
		}
	}
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_PREVIOUS_ID,
		DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.task_previous,"Previous page",NULL,NULL,0,
		!gui_rect_empty(&shell->layout.task_previous),true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_NEXT_ID,
		DESKTOP_SHELL_ACCESSIBILITY_TASKS_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.task_next,"Next page",NULL,NULL,0,
		!gui_rect_empty(&shell->layout.task_next),true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE,
		DESKTOP_SHELL_ACCESSIBILITY_MOBILE_NAV_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.nav_back,"Back",NULL,NULL,0,mobile,true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE+1,
		DESKTOP_SHELL_ACCESSIBILITY_MOBILE_NAV_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.nav_home,"Home",NULL,NULL,
		shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME?
		GUI_ACCESSIBILITY_STATE_SELECTED:0,mobile,true
	)<0)return -1;
	if(desktop_shell_accessibility_control(
		accessibility,DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE+2,
		DESKTOP_SHELL_ACCESSIBILITY_MOBILE_NAV_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
		shell->layout.nav_tasks,"Tasks",NULL,NULL,
		shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS?
		GUI_ACCESSIBILITY_STATE_SELECTED:0,mobile,true
	)<0)return -1;
	accessibility->dirty=false;
	return 0;
}

int desktop_shell_accessibility_publish(
	desktop_shell_accessibility*accessibility,
	const gui_desktop_shell*shell,gui_window_client*client
){
	uint64_t generation;
	if(!accessibility||!shell||!client){errno=EINVAL;return -1;}
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY)){
		accessibility->dirty=false;
		accessibility->published=true;
		return 0;
	}
	if(desktop_shell_accessibility_build(accessibility,shell)<0)return -1;
	if(gui_window_client_accessibility_set(
		client,&accessibility->tree,&generation
	)<0)return -1;
	accessibility->published=true;
	return 0;
}

static int desktop_shell_accessibility_activate(
	desktop_shell_accessibility*accessibility,gui_desktop_shell*shell,
	uint64_t id
){
	gui_desktop_shell_hit hit={GUI_DESKTOP_SHELL_HIT_NONE,GUI_DESKTOP_SHELL_NO_INDEX};
	size_t index;
	int result;
	if(id==DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0};
	else if(id>=DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_BASE&&
		id<DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_BASE+shell->desktop_count)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,
			(size_t)(id-DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_BASE)};
	else if(id>=DESKTOP_SHELL_ACCESSIBILITY_APP_BASE&&
		id<DESKTOP_SHELL_ACCESSIBILITY_APP_BASE+shell->app_count)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,
			(size_t)(id-DESKTOP_SHELL_ACCESSIBILITY_APP_BASE)};
	else if(desktop_shell_accessibility_id_index(
		id,DESKTOP_SHELL_ACCESSIBILITY_TASK_BASE,shell->task_count,&index))
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK,index};
	else if(desktop_shell_accessibility_id_index(
		id,DESKTOP_SHELL_ACCESSIBILITY_TASK_CLOSE_BASE,shell->task_count,&index)){
		result=gui_desktop_shell_close_task(
			shell,index
		);
		if(result<0)return -1;
		accessibility->focused_id=id;
		accessibility->dirty=true;
		return result?:1;
	}
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_PREVIOUS_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_NEXT_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_NEXT,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_PREVIOUS_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP_PREVIOUS,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_DESKTOP_NEXT_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP_NEXT,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_PREVIOUS_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_PREVIOUS,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_LAUNCHER_NEXT_ID)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE+1)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_HOME,0};
	else if(id==DESKTOP_SHELL_ACCESSIBILITY_NAV_BASE+2)
		hit=(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_TASKS,0};
	else{errno=ENOENT;return -1;}
	result=gui_desktop_shell_activate(shell,hit);
	if(result<0)return -1;
	accessibility->focused_id=id;
	accessibility->dirty=true;
	return result?:1;
}

int desktop_shell_accessibility_handle_event(
	desktop_shell_accessibility*accessibility,
	gui_desktop_shell*shell,const struct window_event*event
){
	const gui_accessibility_node*node;
	uint64_t id;
	if(!accessibility||!shell||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	id=event->accessibility.node_id;
	if(event->accessibility.action>=WINDOW_ACCESSIBILITY_ACTION_COUNT){
		errno=EINVAL;
		return -1;
	}
	if(!accessibility->tree.count){errno=EAGAIN;return -1;}
	if(!(node=gui_accessibility_find(&accessibility->tree,id))){errno=ENOENT;return -1;}
	if(node->state&(GUI_ACCESSIBILITY_STATE_DISABLED|GUI_ACCESSIBILITY_STATE_HIDDEN)){
		errno=EACCES;
		return -1;
	}
	if(!(node->actions&GUI_ACCESSIBILITY_ACTION_BIT(
		(gui_accessibility_action)event->accessibility.action
	))) {errno=ENOTSUP;return -1;}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		accessibility->focused_id=id;
		accessibility->dirty=true;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE)
		return desktop_shell_accessibility_activate(accessibility,shell,id);
	errno=ENOTSUP;
	return -1;
}
