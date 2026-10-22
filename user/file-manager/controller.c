/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static bool file_manager_backend_valid(const gui_file_manager_backend_ops*backend){
	return backend&&backend->directory_open&&backend->directory_read&&
		backend->directory_close&&backend->make_directory&&backend->rename_path&&
		backend->copy_path&&backend->remove_path;
}

int gui_file_manager_set_error(
	gui_file_manager*manager,const char*operation,const char*path,int code
){
	if(!code)code=EIO;
	if(manager){
		manager->error=(gui_file_manager_error){
			.visible=true,
			.code=code,
		};
		strlcpy(manager->error.operation,operation?:"operation",
			sizeof(manager->error.operation));
		strlcpy(manager->error.path,path?:"",sizeof(manager->error.path));
	}
	errno=code;
	return -1;
}

void gui_file_manager_clear_error(gui_file_manager*manager){
	if(manager)manager->error=(gui_file_manager_error){0};
}

int gui_file_manager_close_directory(gui_file_manager*manager){
	void*handle;
	if(!manager||!file_manager_backend_valid(manager->backend)){errno=EINVAL;return -1;}
	if(!(handle=manager->directory_handle))return 0;
	manager->directory_handle=NULL;
	return manager->backend->directory_close(manager->backend_opaque,handle);
}

int gui_file_manager_init(
	gui_file_manager*manager,const gui_file_manager_backend_ops*backend,
	void*backend_opaque
){
	if(!manager||!file_manager_backend_valid(backend)){errno=EINVAL;return -1;}
	*manager=(gui_file_manager){
		.backend=backend,
		.backend_opaque=backend_opaque,
		.next_confirmation_token=1,
	};
	gui_file_manager_model_init(&manager->model);
	gui_file_manager_history_init(&manager->history);
	if(file_manager_prompt_init(manager)<0)return -1;
	manager->pointer_index=SIZE_MAX;
	manager->pointer_control=SIZE_MAX;
	manager->last_click_index=SIZE_MAX;
	manager->actions_menu_focus=SIZE_MAX;
	return 0;
}

int gui_file_manager_destroy(gui_file_manager*manager){
	int result;
	if(!manager){errno=EINVAL;return -1;}
	result=gui_file_manager_close_directory(manager);
	manager->confirmation=(gui_file_manager_confirmation){0};
	manager->error=(gui_file_manager_error){0};
	gui_file_manager_cancel_prompt(manager);
	gui_file_manager_history_destroy(&manager->history);
	return result;
}

static int file_manager_load_page(gui_file_manager*manager){
	while(manager->model.count<GUI_FILE_MANAGER_PAGE_CAPACITY&&
		!manager->model.source_done){
		int result=gui_file_manager_load_more(manager);
		if(result<0)return -1;
		if(!result&&!manager->model.source_done)
			return gui_file_manager_set_error(
				manager,"read directory",manager->current_path,EPROTO
			);
	}
	return 0;
}

static int file_manager_replace_directory(
	gui_file_manager*manager,const char*path,bool remember
){
	char*normalized;
	void*handle=NULL,*old;
	int saved;
	if(!(normalized=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_normalize(
		path,normalized,GUI_FILE_MANAGER_PATH_MAX
	)<0){saved=errno;free(normalized);return gui_file_manager_set_error(
		manager,"open directory",path,saved
	);}
	if(manager->backend->directory_open(
		manager->backend_opaque,normalized,&handle
	)<0){saved=errno;free(normalized);return gui_file_manager_set_error(
		manager,"open directory",path,saved
	);}
	old=manager->directory_handle;
	manager->directory_handle=handle;
	if(old&&manager->backend->directory_close(manager->backend_opaque,old)<0){
		saved=errno;
		(void)manager->backend->directory_close(manager->backend_opaque,handle);
		manager->directory_handle=NULL;
		free(normalized);
		return gui_file_manager_set_error(manager,"close directory",path,saved);
	}
	strcpy(manager->current_path,normalized);
	manager->pointer_down=false,manager->pointer_target=FILE_MANAGER_POINTER_NONE;
	manager->pointer_control=SIZE_MAX;
	manager->pointer_index=SIZE_MAX;
	file_manager_action_menu_close(manager);
	manager->last_click_index=SIZE_MAX,manager->last_click_time=0;
	free(normalized);
	manager->model.page_start=0;
	gui_file_manager_model_clear(&manager->model);
	manager->model.page_start=0,manager->source_order=0;
	manager->confirmation=(gui_file_manager_confirmation){0};
	gui_file_manager_cancel_prompt(manager);
	gui_file_manager_clear_error(manager);
	if(remember&&gui_file_manager_history_push(
		&manager->history,manager->current_path
	)<0)return -1;
	return file_manager_load_page(manager);
}

int gui_file_manager_open_directory(
	gui_file_manager*manager,const char*path,bool remember
){
	if(!manager||!file_manager_backend_valid(manager->backend)||!path){
		errno=EINVAL;
		return -1;
	}
	return file_manager_replace_directory(manager,path,remember);
}

int gui_file_manager_load_more(gui_file_manager*manager){
	gui_file_manager_entry*batch;
	size_t capacity,count=0;
	bool done=false;
	int result,saved;
	if(!manager||!manager->directory_handle){errno=EINVAL;return -1;}
	if(manager->model.source_done||
		manager->model.count==GUI_FILE_MANAGER_PAGE_CAPACITY)return 0;
	capacity=GUI_FILE_MANAGER_PAGE_CAPACITY-manager->model.count;
	if(capacity>GUI_FILE_MANAGER_READ_BATCH)capacity=GUI_FILE_MANAGER_READ_BATCH;
	if(!(batch=calloc(capacity,sizeof(*batch))))return -1;
	if(manager->backend->directory_read(
		manager->backend_opaque,manager->directory_handle,batch,
		capacity,&count,&done
	)<0){
		saved=errno;
		free(batch);
		return gui_file_manager_set_error(
			manager,"read directory",manager->current_path,saved
		);
	}
	if(count>capacity){
		free(batch);
		return gui_file_manager_set_error(
			manager,"read directory",manager->current_path,EPROTO
		);
	}
	for(size_t index=0;index<count;index++){
		if(manager->source_order==UINT64_MAX){
			free(batch);
			return gui_file_manager_set_error(
				manager,"read directory",manager->current_path,EOVERFLOW
			);
		}
		batch[index].order=manager->source_order++;
	}
	result=gui_file_manager_model_append(&manager->model,batch,count);
	free(batch);
	if(result<0){
		saved=errno;
		return gui_file_manager_set_error(
			manager,"read directory",manager->current_path,saved
		);
	}
	manager->model.source_done=done;
	return (int)count;
}

static int file_manager_reopen_at(
	gui_file_manager*manager,uint64_t visible_offset
){
	gui_file_manager_entry entry;
	void*handle=NULL;
	uint64_t skipped=0;
	bool done=false;
	size_t count;
	int saved;
	if(manager->backend->directory_open(
		manager->backend_opaque,manager->current_path,&handle
	)<0)return gui_file_manager_set_error(
		manager,"open directory",manager->current_path,errno
	);
	if(gui_file_manager_close_directory(manager)<0){
		saved=errno;
		(void)manager->backend->directory_close(manager->backend_opaque,handle);
		return gui_file_manager_set_error(
			manager,"close directory",manager->current_path,saved
		);
	}
	manager->directory_handle=handle,manager->source_order=0;
	gui_file_manager_model_clear(&manager->model);
	manager->model.page_start=visible_offset;
	while(skipped<visible_offset&&!done){
		count=0;
		if(manager->backend->directory_read(
			manager->backend_opaque,handle,&entry,1,&count,&done
		)<0)return gui_file_manager_set_error(
			manager,"read directory",manager->current_path,errno
		);
		if(count>1||(!count&&!done))return gui_file_manager_set_error(
			manager,"read directory",manager->current_path,EPROTO
		);
		if(!count)continue;
		if(manager->source_order==UINT64_MAX)return gui_file_manager_set_error(
			manager,"read directory",manager->current_path,EOVERFLOW
		);
		entry.order=manager->source_order++;
		if(!strcmp(entry.name,".")||!strcmp(entry.name,"..")||
			(entry.name[0]=='.'&&!manager->model.show_hidden))continue;
		skipped++;
	}
	if(skipped!=visible_offset)return gui_file_manager_set_error(
		manager,"seek directory",manager->current_path,ERANGE
	);
	manager->model.source_done=done;
	if(file_manager_load_page(manager)<0)return -1;
	gui_file_manager_clear_error(manager);
	return 0;
}

int gui_file_manager_reload(gui_file_manager*manager){
	if(!manager||!manager->current_path[0]){errno=EINVAL;return -1;}
	return file_manager_reopen_at(manager,manager->model.page_start);
}

int gui_file_manager_reload_after_operation(gui_file_manager*manager){
	uint64_t target;
	manager->confirmation=(gui_file_manager_confirmation){0};
	target=manager->model.page_start;
	for(;;){
		if(file_manager_reopen_at(manager,target)==0)return 0;
		if(errno!=ERANGE||!target)return -1;
		target=target>GUI_FILE_MANAGER_PAGE_CAPACITY?
			target-GUI_FILE_MANAGER_PAGE_CAPACITY:0;
	}
}

/* Menu state lives with the model, so a front end without the canvas menu can clear it. */
void file_manager_action_menu_close(gui_file_manager*manager){
	if(!manager)return;
	manager->actions_menu_visible=false;
	manager->actions_menu_contextual=false;
	manager->actions_menu_x=0;
	manager->actions_menu_y=0;
	manager->actions_menu_focus=SIZE_MAX;
}

int file_manager_sort_activate(
	gui_file_manager*manager,gui_file_manager_sort_field field
){
	gui_file_manager_sort_direction direction=GUI_FILE_MANAGER_SORT_ASCENDING;
	if(!manager||field>GUI_FILE_MANAGER_SORT_MODIFIED){errno=EINVAL;return -1;}
	if(manager->model.sort_field==field)
		direction=manager->model.sort_direction==GUI_FILE_MANAGER_SORT_ASCENDING?
			GUI_FILE_MANAGER_SORT_DESCENDING:GUI_FILE_MANAGER_SORT_ASCENDING;
	return gui_file_manager_model_sort(&manager->model,field,direction);
}

int gui_file_manager_next_page(gui_file_manager*manager){
	uint64_t current,next;
	if(!manager||!manager->directory_handle){errno=EINVAL;return -1;}
	if(manager->model.source_done)return 0;
	if(manager->model.count>UINT64_MAX-manager->model.page_start)
		return gui_file_manager_set_error(
			manager,"next page",manager->current_path,EOVERFLOW
		);
	current=manager->model.page_start;
	next=current+manager->model.count;
	gui_file_manager_model_clear(&manager->model);
	manager->model.page_start=next;
	if(file_manager_load_page(manager)<0)return -1;
	if(manager->model.count)return 1;
	if(file_manager_reopen_at(manager,current)<0)return -1;
	return 0;
}

int gui_file_manager_previous_page(gui_file_manager*manager){
	uint64_t previous;
	if(!manager||!manager->directory_handle){errno=EINVAL;return -1;}
	if(!manager->model.page_start)return 0;
	previous=manager->model.page_start>GUI_FILE_MANAGER_PAGE_CAPACITY?
		manager->model.page_start-GUI_FILE_MANAGER_PAGE_CAPACITY:0;
	return file_manager_reopen_at(manager,previous)<0?-1:1;
}

static int file_manager_history_move(gui_file_manager*manager,bool forward){
	const char*path;
	size_t old=manager->history.current;
	path=forward?gui_file_manager_history_forward(&manager->history):
		gui_file_manager_history_back(&manager->history);
	if(!path)return 0;
	if(gui_file_manager_open_directory(manager,path,false)==0)return 1;
	manager->history.current=old;
	return -1;
}

static int file_manager_activate(gui_file_manager*manager,size_t index){
	gui_file_manager_entry*entry;
	char*path;
	int result,saved;
	if(index>=manager->model.count){errno=EINVAL;return -1;}
	entry=&manager->model.entries[index];
	if(!(path=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_join(
		manager->current_path,entry->name,path,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(path);return -1;}
	if(entry->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY)
		result=gui_file_manager_open_directory(manager,path,true);
	else if(manager->backend->open_path)
		result=manager->backend->open_path(
			manager->backend_opaque,path,entry->type
		);
	else{errno=EOPNOTSUPP;result=-1;}
	if(result<0){
		saved=errno;
		result=gui_file_manager_set_error(manager,"open",path,saved);
	}
	free(path);
	return result;
}

int gui_file_manager_dispatch(
	gui_file_manager*manager,const gui_file_manager_event*event
){
	char*parent;
	size_t selected=SIZE_MAX,target,step;
	int result;
	if(!manager||!event||event->action>GUI_FILE_MANAGER_ACTION_SELECT_PAGE_DOWN){
		errno=EINVAL;
		return -1;
	}
	switch(event->action){
	case GUI_FILE_MANAGER_ACTION_BACK:return file_manager_history_move(manager,false);
	case GUI_FILE_MANAGER_ACTION_FORWARD:return file_manager_history_move(manager,true);
	case GUI_FILE_MANAGER_ACTION_UP:
		if(!(parent=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
		result=gui_file_manager_path_parent(
			manager->current_path,parent,GUI_FILE_MANAGER_PATH_MAX
		);
		if(result==0&&!strcmp(parent,manager->current_path))result=0;
		else if(result==0)result=gui_file_manager_open_directory(manager,parent,true);
		free(parent);
		return result;
	case GUI_FILE_MANAGER_ACTION_REFRESH:return gui_file_manager_reload(manager);
	case GUI_FILE_MANAGER_ACTION_NEXT_PAGE:return gui_file_manager_next_page(manager);
	case GUI_FILE_MANAGER_ACTION_PREVIOUS_PAGE:return gui_file_manager_previous_page(manager);
	case GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN:
		manager->model.show_hidden=!manager->model.show_hidden;
		return file_manager_reopen_at(manager,0);
	case GUI_FILE_MANAGER_ACTION_LIST_VIEW:
		manager->model.view_mode=GUI_FILE_MANAGER_VIEW_LIST;
		return 1;
	case GUI_FILE_MANAGER_ACTION_GRID_VIEW:
		manager->model.view_mode=GUI_FILE_MANAGER_VIEW_GRID;
		return 1;
	case GUI_FILE_MANAGER_ACTION_SELECT:
		return gui_file_manager_model_select(
			&manager->model,event->index,event->selection_mode
		);
	case GUI_FILE_MANAGER_ACTION_ACTIVATE:return file_manager_activate(manager,event->index);
	case GUI_FILE_MANAGER_ACTION_SCROLL:
		return gui_file_manager_model_scroll(
			&manager->model,event->scroll_x,event->scroll_y
		);
	case GUI_FILE_MANAGER_ACTION_CREATE_DIRECTORY:
		return gui_file_manager_create_directory(manager,event->text);
	case GUI_FILE_MANAGER_ACTION_RENAME:
		return gui_file_manager_rename_selection(manager,event->text);
	case GUI_FILE_MANAGER_ACTION_COPY:
		return gui_file_manager_copy_selection(manager,event->text);
	case GUI_FILE_MANAGER_ACTION_MOVE:
		return gui_file_manager_move_selection(manager,event->text);
	case GUI_FILE_MANAGER_ACTION_DELETE:return gui_file_manager_request_delete(manager);
	case GUI_FILE_MANAGER_ACTION_CONFIRM:
		return gui_file_manager_confirm_delete(manager,event->token);
	case GUI_FILE_MANAGER_ACTION_CANCEL:
		gui_file_manager_cancel_prompt(manager);
		gui_file_manager_cancel_confirmation(manager);
		gui_file_manager_clear_error(manager);
		return 1;
	case GUI_FILE_MANAGER_ACTION_SELECT_ALL:
		return gui_file_manager_model_select_all(&manager->model);
	case GUI_FILE_MANAGER_ACTION_SELECT_FIRST:
	case GUI_FILE_MANAGER_ACTION_SELECT_LAST:
	case GUI_FILE_MANAGER_ACTION_SELECT_PREVIOUS:
	case GUI_FILE_MANAGER_ACTION_SELECT_NEXT:
	case GUI_FILE_MANAGER_ACTION_SELECT_PAGE_UP:
	case GUI_FILE_MANAGER_ACTION_SELECT_PAGE_DOWN:
		if(!manager->model.count)return 0;
		selected=manager->model.selection_cursor;
		if(selected>=manager->model.count)
			for(size_t index=0;index<manager->model.count;index++)
				if(manager->model.entries[index].selected){selected=index;break;}
		step=event->index?:1;
		switch(event->action){
		case GUI_FILE_MANAGER_ACTION_SELECT_FIRST:target=0;break;
		case GUI_FILE_MANAGER_ACTION_SELECT_LAST:
			target=manager->model.count-1;
			break;
		case GUI_FILE_MANAGER_ACTION_SELECT_PREVIOUS:
			target=selected==SIZE_MAX||selected<step?0:selected-step;
			break;
		case GUI_FILE_MANAGER_ACTION_SELECT_NEXT:
			if(selected==SIZE_MAX)target=0;
			else if(step>manager->model.count-1-selected)
				target=manager->model.count-1;
			else target=selected+step;
			break;
		case GUI_FILE_MANAGER_ACTION_SELECT_PAGE_UP:
			target=selected==SIZE_MAX||selected<step?0:selected-step;
			break;
		case GUI_FILE_MANAGER_ACTION_SELECT_PAGE_DOWN:
			if(selected==SIZE_MAX)target=0;
			else if(step>manager->model.count-1-selected)
				target=manager->model.count-1;
			else target=selected+step;
			break;
		default:target=0;break;
		}
		return gui_file_manager_model_select(
			&manager->model,target,event->selection_mode
		);
	}
	errno=EINVAL;
	return -1;
}
