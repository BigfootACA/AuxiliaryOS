/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/i18n.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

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
	gui_accessibility_role role,gui_rect frame,const char*name,bool selected
){
	gui_accessibility_node node={
		.id=id,
		.parent_id=parent,
		.role=role,
		.state=selected?GUI_ACCESSIBILITY_STATE_SELECTED:0,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=frame,
		.name=name,
		.name_length=strlen(name),
	};
	if(accessibility->focused_id==id)node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	return file_manager_accessibility_add(accessibility,&node);
}

static const char*file_manager_accessibility_dialog_title(
	const gui_file_manager*manager
){
	if(manager->prompt.visible)switch(manager->prompt.action){
	case GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY:return gui_i18n_tr("Create folder");
	case GUI_FILE_MANAGER_PROMPT_RENAME:return gui_i18n_tr("Rename");
	case GUI_FILE_MANAGER_PROMPT_COPY:return gui_i18n_tr("Copy to");
	case GUI_FILE_MANAGER_PROMPT_MOVE:return gui_i18n_tr("Move to");
	case GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION:return gui_i18n_tr("Open location");
	}
	if(manager->error.visible)return gui_i18n_tr("File operation failed");
	return gui_i18n_tr("Confirm delete");
}

static const char*file_manager_accessibility_dialog_accept(
	const gui_file_manager*manager
){
	if(manager->prompt.visible)switch(manager->prompt.action){
	case GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY:return gui_i18n_tr("Create");
	case GUI_FILE_MANAGER_PROMPT_RENAME:return gui_i18n_tr("Rename");
	case GUI_FILE_MANAGER_PROMPT_COPY:return gui_i18n_tr("Copy");
	case GUI_FILE_MANAGER_PROMPT_MOVE:return gui_i18n_tr("Move");
	case GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION:return gui_i18n_tr("Open");
	}
	if(manager->confirmation.visible)return gui_i18n_tr("Delete");
	return gui_i18n_tr("OK");
}

int file_manager_accessibility_build(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	const gui_canvas*canvas
){
	gui_accessibility_node node;
	file_manager_layout layout;
	gui_rect frame={0,0,canvas?canvas->width:0,canvas?canvas->height:0};
	if(!accessibility||!manager||!canvas||!accessibility->nodes){
		errno=EINVAL;
		return -1;
	}
	if(gui_accessibility_tree_init(
		&accessibility->tree,accessibility->nodes,
		FILE_MANAGER_ACCESSIBILITY_NODE_CAPACITY
	)<0)return -1;
	if(file_manager_layout_build(manager,&frame,&layout)<0)return -1;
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
		.frame=layout.toolbar,
		.name=gui_i18n_tr("File actions"),
		.name_length=strlen(gui_i18n_tr("File actions")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_PATH_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_GROUP,
		.frame=layout.path,
		.name=gui_i18n_tr("Path"),
		.name_length=strlen(gui_i18n_tr("Path")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_PATH_CONTROL_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_PATH_ID,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
			GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame=layout.path,
		.name=gui_i18n_tr("Open location"),
		.name_length=strlen(gui_i18n_tr("Open location")),
		.value=manager->current_path,
		.value_length=strlen(manager->current_path),
	};
	if(accessibility->focused_id==node.id)
		node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_CONTENT_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LIST,
		.frame=layout.content,
		.name=gui_i18n_tr("Directory contents"),
		.name_length=strlen(gui_i18n_tr("Directory contents")),
		.value=manager->current_path,
		.value_length=strlen(manager->current_path),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	if(layout.list_header_count){
		node=(gui_accessibility_node){
			.id=FILE_MANAGER_ACCESSIBILITY_HEADER_ID,
			.parent_id=FILE_MANAGER_ACCESSIBILITY_CONTENT_ID,
			.role=GUI_ACCESSIBILITY_ROLE_GROUP,
			.frame=(gui_rect){
				layout.content.x,layout.content.y,layout.content.width,
				layout.list_header_controls[0].height,
			},
			.name=gui_i18n_tr("Sort"),
			.name_length=strlen(gui_i18n_tr("Sort")),
		};
		if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
		for(size_t index=0;index<layout.list_header_count;index++){
			gui_file_manager_sort_field field=(gui_file_manager_sort_field)index;
			bool selected=manager->model.sort_field==field;
			const char*name=gui_i18n_tr(file_manager_sort_label(field));
			const char*value=selected?gui_i18n_tr(
				manager->model.sort_direction==GUI_FILE_MANAGER_SORT_ASCENDING?
					"Ascending":"Descending"
			):NULL;
			node=(gui_accessibility_node){
				.id=FILE_MANAGER_ACCESSIBILITY_HEADER_BASE+index,
				.parent_id=FILE_MANAGER_ACCESSIBILITY_HEADER_ID,
				.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
				.state=selected?GUI_ACCESSIBILITY_STATE_SELECTED:0,
				.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
					GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
				.frame=layout.list_header_controls[index],
				.name=name,
				.name_length=strlen(name),
				.value=value,
				.value_length=value?strlen(value):0,
			};
			if(accessibility->focused_id==node.id)
				node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
			if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
		}
	}
	node=(gui_accessibility_node){
		.id=FILE_MANAGER_ACCESSIBILITY_STATUS_ID,
		.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LABEL,
		.state=GUI_ACCESSIBILITY_STATE_READ_ONLY,
		.frame=layout.status,
		.name=gui_i18n_tr("Status"),
		.name_length=strlen(gui_i18n_tr("Status")),
	};
	if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
	for(size_t index=0;index<layout.toolbar_count;index++){
		const file_manager_control*control=file_manager_toolbar_control(index);
		if(file_manager_accessibility_choice(
			accessibility,FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE+index,
			FILE_MANAGER_ACCESSIBILITY_TOOLBAR_ID,
			GUI_ACCESSIBILITY_ROLE_BUTTON,layout.toolbar_controls[index],
			gui_i18n_tr(control->label),file_manager_control_selected(manager,control)
		)<0)return -1;
	}
	for(size_t index=0;index<layout.page_control_count;index++){
		const file_manager_control*control=file_manager_page_control(index);
		if(file_manager_accessibility_choice(
			accessibility,FILE_MANAGER_ACCESSIBILITY_PAGE_BASE+index,
			FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
			GUI_ACCESSIBILITY_ROLE_BUTTON,layout.page_controls[index],
			gui_i18n_tr(control->label),false
		)<0)return -1;
	}
	if(manager->actions_menu_visible){
		node=(gui_accessibility_node){
			.id=FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_ID,
			.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_MENU,
			.frame=layout.action_menu,
			.name=gui_i18n_tr("Actions"),
			.name_length=strlen(gui_i18n_tr("Actions")),
		};
		if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
		for(size_t index=0;index<layout.action_menu_count;index++){
			const file_manager_control*control=file_manager_action_menu_control(index);
			if(file_manager_accessibility_choice(
				accessibility,FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE+index,
				FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_ID,
				GUI_ACCESSIBILITY_ROLE_MENU_ITEM,layout.action_menu_controls[index],
				gui_i18n_tr(control->label),file_manager_control_selected(manager,control)
			)<0)return -1;
		}
	}
	if(manager->prompt.visible||manager->confirmation.visible||manager->error.visible){
		const char*title=file_manager_accessibility_dialog_title(manager);
		node=(gui_accessibility_node){
			.id=FILE_MANAGER_ACCESSIBILITY_DIALOG_ID,
			.parent_id=FILE_MANAGER_ACCESSIBILITY_WINDOW_ID,
			.role=GUI_ACCESSIBILITY_ROLE_DIALOG,
			.frame=layout.dialog,
			.name=title,
			.name_length=strlen(title),
		};
		if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
		if(manager->prompt.visible){
			node=(gui_accessibility_node){
				.id=FILE_MANAGER_ACCESSIBILITY_DIALOG_FIELD_ID,
				.parent_id=FILE_MANAGER_ACCESSIBILITY_DIALOG_ID,
				.role=GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
				.frame=layout.dialog_field,
				.name=title,
				.name_length=strlen(title),
				.value=manager->prompt.edit.text,
				.value_length=manager->prompt.edit.length,
				.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
					GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			};
			if(accessibility->focused_id==node.id)
				node.state|=GUI_ACCESSIBILITY_STATE_FOCUSED;
			if(file_manager_accessibility_add(accessibility,&node)<0)return -1;
		}
		if(!manager->error.visible&&file_manager_accessibility_choice(
			accessibility,FILE_MANAGER_ACCESSIBILITY_DIALOG_CANCEL_ID,
			FILE_MANAGER_ACCESSIBILITY_DIALOG_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			layout.dialog_cancel,gui_i18n_tr("Cancel"),false
		)<0)return -1;
		if(file_manager_accessibility_choice(
			accessibility,FILE_MANAGER_ACCESSIBILITY_DIALOG_ACCEPT_ID,
			FILE_MANAGER_ACCESSIBILITY_DIALOG_ID,GUI_ACCESSIBILITY_ROLE_BUTTON,
			layout.dialog_accept,file_manager_accessibility_dialog_accept(manager),false
		)<0)return -1;
	}
	for(size_t index=0;index<manager->model.count;index++){
		gui_rect entry_frame=file_manager_layout_entry_frame(manager,&layout,index);
		gui_rect intersection;
		bool visible=gui_rect_intersect(&entry_frame,&layout.content,&intersection);
		gui_accessibility_node entry={
			.id=FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE+index,
			.parent_id=FILE_MANAGER_ACCESSIBILITY_CONTENT_ID,
			.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			.state=manager->model.entries[index].selected?
				GUI_ACCESSIBILITY_STATE_SELECTED:0,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=entry_frame,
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
	size_t index;
	if(!accessibility||!manager||!event||
		event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	id=event->accessibility.node_id;
	if(id>=FILE_MANAGER_ACCESSIBILITY_HEADER_BASE&&
		id<FILE_MANAGER_ACCESSIBILITY_HEADER_BASE+FILE_MANAGER_SORT_FIELD_COUNT){
		if(manager->model.view_mode!=GUI_FILE_MANAGER_VIEW_LIST){errno=ENOENT;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			if(file_manager_sort_activate(
				manager,(gui_file_manager_sort_field)(id-FILE_MANAGER_ACCESSIBILITY_HEADER_BASE)
			)<0)return -1;
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id==FILE_MANAGER_ACCESSIBILITY_PATH_CONTROL_ID){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			if(gui_file_manager_begin_prompt(
				manager,GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION
			)<0)return -1;
			accessibility->focused_id=FILE_MANAGER_ACCESSIBILITY_DIALOG_FIELD_ID;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id>=FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE&&
		id<FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE+
			file_manager_toolbar_control_count()){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			index=(size_t)(id-FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE);
			if(file_manager_control_activate(
				manager,file_manager_toolbar_control(index)
			)<0)return -1;
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id>=FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE&&
		id<FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE+
			file_manager_action_menu_control_count()){
		if(!manager->actions_menu_visible){errno=ENOENT;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			index=(size_t)(id-FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE);
			if(file_manager_control_activate(
				manager,file_manager_action_menu_control(index)
			)<0)return -1;
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id>=FILE_MANAGER_ACCESSIBILITY_PAGE_BASE&&
		id<FILE_MANAGER_ACCESSIBILITY_PAGE_BASE+
			file_manager_page_control_count()){
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			index=(size_t)(id-FILE_MANAGER_ACCESSIBILITY_PAGE_BASE);
			if(file_manager_control_activate(
				manager,file_manager_page_control(index)
			)<0)return -1;
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id==FILE_MANAGER_ACCESSIBILITY_DIALOG_FIELD_ID){
		if(!manager->prompt.visible){errno=ENOENT;return -1;}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS||
			event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			accessibility->focused_id=id;
			return 1;
		}
		errno=ENOTSUP;
		return -1;
	}
	if(id==FILE_MANAGER_ACCESSIBILITY_DIALOG_CANCEL_ID||
		id==FILE_MANAGER_ACCESSIBILITY_DIALOG_ACCEPT_ID){
		if(!manager->prompt.visible&&!manager->confirmation.visible&&
			!manager->error.visible){errno=ENOENT;return -1;}
		if(id==FILE_MANAGER_ACCESSIBILITY_DIALOG_CANCEL_ID&&manager->error.visible){
			errno=ENOENT;
			return -1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
			accessibility->focused_id=id;
			return 1;
		}
		if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
			if(file_manager_dialog_activate(
				manager,id==FILE_MANAGER_ACCESSIBILITY_DIALOG_ACCEPT_ID
			)<0)return -1;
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
