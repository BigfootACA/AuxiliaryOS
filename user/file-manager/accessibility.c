/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static const char*const file_manager_accessibility_toolbar_names[]={
	"Back","Forward","Up","Refresh","List","Grid","Hidden",
};

static const gui_file_manager_action file_manager_accessibility_toolbar_actions[]={
	GUI_FILE_MANAGER_ACTION_BACK,
	GUI_FILE_MANAGER_ACTION_FORWARD,
	GUI_FILE_MANAGER_ACTION_UP,
	GUI_FILE_MANAGER_ACTION_REFRESH,
	GUI_FILE_MANAGER_ACTION_LIST_VIEW,
	GUI_FILE_MANAGER_ACTION_GRID_VIEW,
	GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN,
};

static const uint32_t file_manager_accessibility_toolbar_widths[]={30,30,30,68,46,46,58};

static const char*file_manager_accessibility_type_name(
	gui_file_manager_entry_type type
){
	switch(type){
	case GUI_FILE_MANAGER_ENTRY_FILE:return gui_i18n_tr("File");
	case GUI_FILE_MANAGER_ENTRY_DIRECTORY:return gui_i18n_tr("Folder");
	case GUI_FILE_MANAGER_ENTRY_SYMLINK:return gui_i18n_tr("Link");
	case GUI_FILE_MANAGER_ENTRY_DEVICE:return gui_i18n_tr("Device");
	case GUI_FILE_MANAGER_ENTRY_FIFO:return "FIFO";
	case GUI_FILE_MANAGER_ENTRY_SOCKET:return "Socket";
	case GUI_FILE_MANAGER_ENTRY_UNKNOWN:return gui_i18n_tr("Unknown");
	}
	return gui_i18n_tr("Unknown");
}

static int file_manager_accessibility_add(
	file_manager_accessibility*accessibility,const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&accessibility->tree,node);
}

static gui_rect file_manager_accessibility_content(
	const gui_canvas*canvas
){
	return (gui_rect){
		0,(int32_t)(FILE_MANAGER_TOOLBAR_HEIGHT+FILE_MANAGER_PATH_HEIGHT),
		canvas->width,canvas->height>FILE_MANAGER_TOOLBAR_HEIGHT+
			FILE_MANAGER_PATH_HEIGHT+FILE_MANAGER_STATUS_HEIGHT?
			canvas->height-FILE_MANAGER_TOOLBAR_HEIGHT-FILE_MANAGER_PATH_HEIGHT-
			FILE_MANAGER_STATUS_HEIGHT:0,
	};
}

static gui_rect file_manager_accessibility_entry_frame(
	const gui_file_manager*manager,const gui_canvas*canvas,size_t index
){
	gui_rect content=file_manager_accessibility_content(canvas);
	if(manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST)
		return (gui_rect){
			content.x,content.y+(int32_t)FILE_MANAGER_HEADER_HEIGHT+
				(int32_t)(index*FILE_MANAGER_ROW_HEIGHT)-
				(int32_t)manager->model.scroll.offset_y,
			content.width,FILE_MANAGER_ROW_HEIGHT,
		};
	{
		uint64_t columns=content.width/FILE_MANAGER_TILE_WIDTH;
		if(!columns)columns=1;
		return (gui_rect){
			(int32_t)((index%columns)*FILE_MANAGER_TILE_WIDTH),
			content.y+(int32_t)((index/columns)*FILE_MANAGER_TILE_HEIGHT)-
				(int32_t)manager->model.scroll.offset_y,
			FILE_MANAGER_TILE_WIDTH,FILE_MANAGER_TILE_HEIGHT,
		};
	}
}

int file_manager_accessibility_init(file_manager_accessibility*accessibility){
	if(!accessibility){errno=EINVAL;return -1;}
	memset(accessibility,0,sizeof(*accessibility));
	accessibility->nodes=calloc(
		FILE_MANAGER_ACCESSIBILITY_NODE_CAPACITY,
		sizeof(accessibility->nodes[0])
	);
	if(!accessibility->nodes)return -1;
	return 0;
}

void file_manager_accessibility_destroy(file_manager_accessibility*accessibility){
	if(!accessibility)return;
	free(accessibility->nodes);
	accessibility->nodes=NULL;
	accessibility->focused_id=0;
}

static int file_manager_accessibility_choice(
	file_manager_accessibility*accessibility,uint64_t id,uint64_t parent,
	uint64_t hit,gui_rect frame,const char*name,bool selected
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
	if(accessibility->focused_id==hit)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	return file_manager_accessibility_add(accessibility,&node);
}

int file_manager_accessibility_build(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	const gui_canvas*canvas
){
	gui_accessibility_node node;
	gui_rect content;
	int32_t x;
	if(!accessibility||!manager||!canvas||!accessibility->nodes){
		errno=EINVAL;
		return -1;
	}
	if(gui_accessibility_tree_init(
		&accessibility->tree,accessibility->nodes,
		FILE_MANAGER_ACCESSIBILITY_NODE_CAPACITY
	)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,canvas->width,canvas->height},
		.name=gui_i18n_tr("Files"),
		.name_length=strlen(gui_i18n_tr("Files")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,canvas->width,canvas->height},
		.name=gui_i18n_tr("Files"),
		.name_length=strlen(gui_i18n_tr("Files")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_TOOLBAR_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=(gui_rect){0,0,canvas->width,FILE_MANAGER_TOOLBAR_HEIGHT},
		.name=gui_i18n_tr("File actions"),
		.name_length=strlen(gui_i18n_tr("File actions")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_PATH_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=(gui_rect){0,FILE_MANAGER_TOOLBAR_HEIGHT,canvas->width,FILE_MANAGER_PATH_HEIGHT},
		.name=gui_i18n_tr("Path"),
		.name_length=strlen(gui_i18n_tr("Path")),
		.value=manager->current_path,
		.value_length=strlen(manager->current_path),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	content=file_manager_accessibility_content(canvas);
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_CONTENT_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LIST,
		.frame=content,
		.name=gui_i18n_tr("Directory contents"),
		.name_length=strlen(gui_i18n_tr("Directory contents")),
		.value=manager->current_path,
		.value_length=strlen(manager->current_path),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_STATUS_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=(gui_rect){0,(int32_t)(canvas->height>FILE_MANAGER_STATUS_HEIGHT?
			canvas->height-FILE_MANAGER_STATUS_HEIGHT:0),canvas->width,
			FILE_MANAGER_STATUS_HEIGHT},
		.name=gui_i18n_tr("Status"),
		.name_length=strlen(gui_i18n_tr("Status")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	x=FILE_MANAGER_TOOLBAR_PADDING;
	for(size_t index=0;index<sizeof(file_manager_accessibility_toolbar_actions)/
		sizeof(file_manager_accessibility_toolbar_actions[0]);index++){
		gui_rect frame={x,4,file_manager_accessibility_toolbar_widths[index],
			FILE_MANAGER_TOOLBAR_HEIGHT-8};
		bool selected=(index==4&&manager->model.view_mode==GUI_FILE_MANAGER_VIEW_LIST)||
			(index==5&&manager->model.view_mode==GUI_FILE_MANAGER_VIEW_GRID)||
			(index==6&&manager->model.show_hidden);
		if((uint64_t)(uint32_t)x+frame.width>canvas->width)break;
		if(file_manager_accessibility_choice(
			accessibility,FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE+index,
			FILE_MANAGER_ACCESSIBILITY_TOOLBAR_ID,
			file_manager_accessibility_toolbar_actions[index],frame,
			gui_i18n_tr(file_manager_accessibility_toolbar_names[index]),selected
		)<0)return -1;
		x+=(int32_t)(frame.width+FILE_MANAGER_TOOLBAR_SPACING);
	}
	for(size_t index=0;index<manager->model.count;index++){
		gui_rect frame=file_manager_accessibility_entry_frame(manager,canvas,index);
		gui_rect intersection;
		bool visible=gui_rect_intersect(&frame,&content,&intersection);
		gui_accessibility_node entry={
			.id=FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE+index,
			.parent_id=FILE_MANAGER_ACCESSIBILITY_CONTENT_ID,
			.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			.state=manager->model.entries[index].selected?
				GUI_ACCESSIBILITY_STATE_SELECTED:0,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=frame,
			.name=manager->model.entries[index].name,
			.name_length=strlen(manager->model.entries[index].name),
			.value=file_manager_accessibility_type_name(
				manager->model.entries[index].type
			),
			.value_length=strlen(file_manager_accessibility_type_name(
				manager->model.entries[index].type
			)),
		};
		if(!visible)entry.state|=GUI_ACCESSIBILITY_STATE_HIDDEN;
		if(accessibility->focused_id==entry.id&&visible)
			entry.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(file_manager_accessibility_add(accessibility,&entry)<0)return -1;
	}
	return 0;
}

int file_manager_accessibility_publish(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	gui_window_client*client,const gui_canvas*canvas
){
	uint64_t generation;
	if(!accessibility||!manager||!client||!canvas){errno=EINVAL;return -1;}
	if(!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(file_manager_accessibility_build(accessibility,manager,canvas)<0)return -1;
	return gui_window_client_accessibility_set(
		client,&accessibility->tree,&generation
	);
}

int file_manager_accessibility_handle_event(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	const struct window_event*event
){
	uint64_t id;
	gui_file_manager_event dispatch;
	if(!accessibility||!manager||!event||
		event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	id=event->accessibility.node_id;
	if(id>=FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE&&
		id<FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE+
			sizeof(file_manager_accessibility_toolbar_actions)/
			sizeof(file_manager_accessibility_toolbar_actions[0])){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			dispatch=(gui_file_manager_event){
				.action=file_manager_accessibility_toolbar_actions[id-
					FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE],
			};
			if(gui_file_manager_dispatch(manager,&dispatch)<0)return -1;
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id>=FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE&&
		id<FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE+manager->model.count){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			dispatch=(gui_file_manager_event){
				.action=GUI_FILE_MANAGER_ACTION_ACTIVATE,
				.index=(size_t)(id-FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE),
			};
			if(gui_file_manager_dispatch(manager,&dispatch)<0)return -1;
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	errno=ENOENT;
	return -1;
}
