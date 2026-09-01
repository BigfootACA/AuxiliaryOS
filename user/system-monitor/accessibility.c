/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define SYSTEM_MONITOR_ACCESSIBILITY_FILTER_INITIAL_CAPACITY 64U

static const char*const system_monitor_accessibility_sort_names[]={
	"Sort by PID","Sort by CPU","Sort by memory","Sort by name",
};

static const system_monitor_sort system_monitor_accessibility_sorts[]={
	SYSTEM_MONITOR_SORT_PID,
	SYSTEM_MONITOR_SORT_CPU,
	SYSTEM_MONITOR_SORT_MEMORY,
	SYSTEM_MONITOR_SORT_NAME,
};

static const char*const system_monitor_accessibility_toolbar_names[]={
	"Pause","Refresh","Terminate","Kill",
};

static gui_rect system_monitor_accessibility_dialog(
	const system_monitor_app*app
){
	uint32_t padding=app->theme.padding;
	uint32_t width=app->canvas.width-padding*2;
	uint32_t height=app->canvas.height-padding*2;
	if(width>560)width=560;
	if(height>160)height=160;
	return (gui_rect){
		(int32_t)((app->canvas.width-width)/2),
		(int32_t)((app->canvas.height-height)/2),width,height,
	};
}

static int system_monitor_accessibility_add(
	system_monitor_accessibility*accessibility,
	const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&accessibility->tree,node);
}

static int system_monitor_accessibility_reserve(
	system_monitor_accessibility*accessibility,size_t required
){
	gui_accessibility_node*nodes;
	char(*values)[32];
	size_t capacity;
	if(required>WINDOW_ACCESSIBILITY_NODE_MAX){errno=E2BIG;return -1;}
	if(required<=accessibility->capacity)return 0;
	capacity=accessibility->capacity?:SYSTEM_MONITOR_ACCESSIBILITY_INITIAL_CAPACITY;
	while(capacity<required){
		if(capacity>WINDOW_ACCESSIBILITY_NODE_MAX/2U){
			capacity=WINDOW_ACCESSIBILITY_NODE_MAX;
			break;
		}
		capacity*=2U;
	}
	if(!(nodes=calloc(capacity,sizeof(nodes[0]))))return -1;
	if(!(values=calloc(capacity,sizeof(values[0])))){free(nodes);return -1;}
	free(accessibility->nodes);
	free(accessibility->values);
	accessibility->nodes=nodes,accessibility->values=values;
	accessibility->capacity=capacity;
	return 0;
}

static int system_monitor_accessibility_filter(
	system_monitor_accessibility*accessibility,const system_monitor_model*model
){
	char*value;
	size_t required,capacity;
	if(model->filter_length==SIZE_MAX){errno=EOVERFLOW;return -1;}
	required=model->filter_length+1U;
	if(required>accessibility->filter_value_capacity){
		capacity=accessibility->filter_value_capacity?:
			SYSTEM_MONITOR_ACCESSIBILITY_FILTER_INITIAL_CAPACITY;
		while(capacity<required){
			if(capacity>SIZE_MAX/2U){capacity=required;break;}
			capacity*=2U;
		}
		if(!(value=realloc(accessibility->filter_value,capacity))){errno=ENOMEM;return -1;}
		accessibility->filter_value=value;
		accessibility->filter_value_capacity=capacity;
	}
	memcpy(
		accessibility->filter_value,system_monitor_model_filter_text(model),
		required
	);
	return 0;
}

static bool system_monitor_accessibility_process_visible(
	const system_monitor_app*app,size_t index
){
	return index>=app->model.first_visible&&
		index<app->model.first_visible+app->model.visible_rows&&
		index<app->model.view_count;
}

int system_monitor_accessibility_init(
	system_monitor_accessibility*accessibility
){
	if(!accessibility){errno=EINVAL;return -1;}
	memset(accessibility,0,sizeof(*accessibility));
	return system_monitor_accessibility_reserve(
		accessibility,SYSTEM_MONITOR_ACCESSIBILITY_INITIAL_CAPACITY
	);
}

void system_monitor_accessibility_destroy(
	system_monitor_accessibility*accessibility
){
	if(!accessibility)return;
	free(accessibility->nodes),free(accessibility->values),free(accessibility->filter_value);
	accessibility->nodes=NULL,accessibility->values=NULL;
	accessibility->filter_value=NULL;
	accessibility->capacity=0,accessibility->filter_value_capacity=0;
	accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
	accessibility->tree=(gui_accessibility_tree){0};
}

int system_monitor_accessibility_build(
	system_monitor_accessibility*accessibility,system_monitor_app*app
){
	gui_accessibility_node node;
	const system_monitor_process*process;
	size_t first,end,required,value_index=0;
	uint32_t state;
	if(!accessibility||!app||!accessibility->nodes||!accessibility->values){
		errno=EINVAL;
		return -1;
	}
	first=app->model.first_visible<app->model.view_count?
		app->model.first_visible:app->model.view_count;
	end=app->model.visible_rows>app->model.view_count-first?
		app->model.view_count:first+app->model.visible_rows;
	if(end-first>SIZE_MAX-32U){errno=EOVERFLOW;return -1;}
	required=end-first+32U;
	if(system_monitor_accessibility_reserve(accessibility,required)<0||
		system_monitor_accessibility_filter(accessibility,&app->model)<0||
		gui_accessibility_tree_init(
			&accessibility->tree,accessibility->nodes,accessibility->capacity
		)<0)return -1;
	(void)snprintf(accessibility->summary,sizeof(accessibility->summary),
		"CPU %u.%02u%%, %zu %s, %u %s",
		app->model.cpu_basis_points/100,app->model.cpu_basis_points%100,
		app->model.view_count,gui_i18n_tr("processes"),app->model.snapshot.runnable,
		gui_i18n_tr("runnable")
	);
	process=system_monitor_model_selected(&app->model);
	if(process)(void)snprintf(accessibility->details,sizeof(accessibility->details),
		"%s, PID %d, %s %c, RSS %llu KiB",
		process->identity.name,(int)process->identity.pid,gui_i18n_tr("state"),process->state,
		(unsigned long long)process->rss_kib
	);
	else strlcpy(accessibility->details,gui_i18n_tr("No process selected"),
		sizeof(accessibility->details));
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,app->canvas.width,app->canvas.height},
		.name=gui_i18n_tr("System Monitor"),
		.name_length=strlen(gui_i18n_tr("System Monitor")),
	};
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID,
		.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,app->canvas.width,app->canvas.height},
		.name=gui_i18n_tr("System Monitor"),
		.name_length=strlen(gui_i18n_tr("System Monitor")),
	};
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_SUMMARY_ID,
		.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=app->layout.summary,
		.name=gui_i18n_tr("System summary"),
		.name_length=strlen(gui_i18n_tr("System summary")),
		.value=accessibility->summary,
		.value_length=strlen(accessibility->summary),
	};
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_ID,
		.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=app->layout.toolbar,
		.name=gui_i18n_tr("Monitor actions"),
		.name_length=strlen(gui_i18n_tr("Monitor actions")),
	};
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_FILTER_ID,
		.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_ID,
		.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=app->layout.filter,
		.name=gui_i18n_tr("Process filter"),
		.name_length=strlen(gui_i18n_tr("Process filter")),
		.value=accessibility->filter_value,
		.value_length=app->model.filter_length,
	};
	if(accessibility->focused_id==node.id)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_TABLE_ID,
		.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LIST,
		.frame=app->layout.table_body,
		.name=gui_i18n_tr("Processes"),
		.name_length=strlen(gui_i18n_tr("Processes")),
	};
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=SYSTEM_MONITOR_ACCESSIBILITY_DETAILS_ID,
		.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=app->layout.details,
		.name=gui_i18n_tr("Selected process"),
		.name_length=strlen(gui_i18n_tr("Selected process")),
		.value=accessibility->details,
		.value_length=strlen(accessibility->details),
	};
	if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	for(size_t index=0;index<4;index++){
		gui_rect frame=index==0?app->layout.pid_column:index==1?
			app->layout.cpu_column:index==2?app->layout.memory_column:
			app->layout.name_column;
		node=(gui_accessibility_node){
			.id=SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_BASE+index,
			.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_TABLE_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=frame,
			.name=gui_i18n_tr(system_monitor_accessibility_sort_names[index]),
			.name_length=strlen(gui_i18n_tr(system_monitor_accessibility_sort_names[index])),
		};
		if(accessibility->focused_id==node.id)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	}
	for(size_t index=0;index<4;index++){
		gui_rect frame=index==0?app->layout.pause_button:index==1?
			app->layout.refresh_button:index==2?app->layout.term_button:
			app->layout.kill_button;
		state=index==0&&app->model.paused?GUI_ACCESSIBILITY_STATE_SELECTED:0;
		node=(gui_accessibility_node){
			.id=SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_BASE+4+index,
			.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.state=state,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=frame,
			.name=gui_i18n_tr(system_monitor_accessibility_toolbar_names[index]),
			.name_length=strlen(gui_i18n_tr(system_monitor_accessibility_toolbar_names[index])),
		};
		if((index>=2&&!process)||
			(index>=2&&process->identity.pid==1))
			node.state|=GUI_ACCESSIBILITY_STATE_DISABLED,node.actions=0;
		if(accessibility->focused_id==node.id&&node.actions)
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		else if(accessibility->focused_id==node.id)
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
		if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	}
	for(size_t index=first;index<end;index++,value_index++){
		const system_monitor_process*entry=&app->model.snapshot.processes[
			app->model.view[index]
		];
		int64_t relative=(int64_t)index-(int64_t)app->model.first_visible;
		bool visible=system_monitor_accessibility_process_visible(app,index);
		if(index>UINT64_MAX-SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE){
			errno=EOVERFLOW;
			return -1;
		}
		(void)snprintf(accessibility->values[value_index],
			sizeof(accessibility->values[value_index]),"PID %d",
			(int)entry->identity.pid);
		node=(gui_accessibility_node){
			.id=SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE+index,
			.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_TABLE_ID,
			.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			.state=index==app->model.selected_view?GUI_ACCESSIBILITY_STATE_SELECTED:0,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=(gui_rect){
				app->layout.table_body.x,
				app->layout.table_body.y+(int32_t)(relative*(int64_t)
					app->layout.row_height),
				app->layout.table_body.width,app->layout.row_height,
			},
			.name=entry->identity.name,
			.name_length=strlen(entry->identity.name),
			.value=accessibility->values[value_index],
			.value_length=strlen(accessibility->values[value_index]),
			.description=entry->command,
			.description_length=strlen(entry->command),
		};
		if(!visible||app->model.confirmation!=SYSTEM_MONITOR_CONFIRM_NONE)
			node.state|=GUI_ACCESSIBILITY_STATE_HIDDEN;
		if(accessibility->focused_id==node.id&&
			!(node.state&GUI_ACCESSIBILITY_STATE_HIDDEN))
			node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		else if(accessibility->focused_id==node.id)
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
		if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	}
	if(app->model.confirmation!=SYSTEM_MONITOR_CONFIRM_NONE){
		gui_rect dialog=system_monitor_accessibility_dialog(app);
		node=(gui_accessibility_node){
			.id=SYSTEM_MONITOR_ACCESSIBILITY_DIALOG_ID,
			.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_DIALOG,
			.frame=dialog,
			.name=gui_i18n_tr("Signal confirmation"),
			.name_length=strlen(gui_i18n_tr("Signal confirmation")),
			.description=app->model.confirmation_identity.name,
			.description_length=strlen(app->model.confirmation_identity.name),
		};
		if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
		node=(gui_accessibility_node){
			.id=SYSTEM_MONITOR_ACCESSIBILITY_CANCEL_ID,
			.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_DIALOG_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=app->layout.cancel_button,
			.name=gui_i18n_tr("Cancel"),
			.name_length=strlen(gui_i18n_tr("Cancel")),
		};
		if(accessibility->focused_id==node.id)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
		node=(gui_accessibility_node){
			.id=SYSTEM_MONITOR_ACCESSIBILITY_CONFIRM_ID,
			.parent_id=SYSTEM_MONITOR_ACCESSIBILITY_DIALOG_ID,
			.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=app->layout.confirm_button,
			.name=gui_i18n_tr("Confirm"),
			.name_length=strlen(gui_i18n_tr("Confirm")),
		};
		if(accessibility->focused_id==node.id)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(system_monitor_accessibility_add(accessibility,&node)<0)return -1;
	}
	return 0;
}

int system_monitor_accessibility_publish(
	system_monitor_accessibility*accessibility,system_monitor_app*app
){
	uint64_t generation;
	if(!accessibility||!app){errno=EINVAL;return -1;}
	if(!(app->window.caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(system_monitor_accessibility_build(accessibility,app)<0)return -1;
	return gui_window_client_accessibility_set(
		&app->window,&accessibility->tree,&generation
	);
}

static int system_monitor_accessibility_action(
	system_monitor_accessibility*accessibility,system_monitor_app*app,
	size_t index
){
	int result;
	if(index<4)return system_monitor_model_set_sort(
		&app->model,system_monitor_accessibility_sorts[index]
	);
	switch(index-4){
	case 0:return system_monitor_model_toggle_pause(&app->model);
	case 1:return system_monitor_model_refresh(&app->model,true);
	case 2:case 3:
		result=system_monitor_model_request_signal(
			&app->model,index==7?SYSTEM_MONITOR_CONFIRM_KILL:
			SYSTEM_MONITOR_CONFIRM_TERM
		);
		if(result>=0)accessibility->focused_id=
			SYSTEM_MONITOR_ACCESSIBILITY_CONFIRM_ID;
		return result;
	}
	errno=EINVAL;
	return -1;
}

int system_monitor_accessibility_handle_event(
	system_monitor_accessibility*accessibility,system_monitor_app*app,
	const struct window_event*event
){
	uint64_t id;
	size_t index;
	int result;
	if(!accessibility||!app||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	id=event->accessibility.node_id;
	if(id==SYSTEM_MONITOR_ACCESSIBILITY_FILTER_ID){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS||
			event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			accessibility->focused_id=id,app->filter_editing=true;
			app->model.dirty=true;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id>=SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_BASE&&
		id<SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_BASE+8){
		index=(size_t)(id-SYSTEM_MONITOR_ACCESSIBILITY_TOOLBAR_BASE);
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			result=system_monitor_accessibility_action(accessibility,app,index);
			if(result<0)return -1;
			accessibility->focused_id=app->model.confirmation?
				SYSTEM_MONITOR_ACCESSIBILITY_CONFIRM_ID:id;
			app->model.dirty=true;
			return result?:1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id>=SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE&&
		id-SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE<app->model.view_count){
		index=(size_t)(id-SYSTEM_MONITOR_ACCESSIBILITY_PROCESS_BASE);
		if(app->model.confirmation){errno=EACCES;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS||
			event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			result=system_monitor_model_select(&app->model,index);
			if(result<0)return -1;
			accessibility->focused_id=id;
			return result?:1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id==SYSTEM_MONITOR_ACCESSIBILITY_CANCEL_ID||
		id==SYSTEM_MONITOR_ACCESSIBILITY_CONFIRM_ID){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			result=id==SYSTEM_MONITOR_ACCESSIBILITY_CANCEL_ID?
				system_monitor_model_cancel_signal(&app->model):
				system_monitor_model_confirm_signal(&app->model);
			if(result<0)return -1;
			accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
			return result?:1;
		}
	}
	errno=ENOENT;
	return -1;
}
