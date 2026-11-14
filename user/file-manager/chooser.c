/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int file_manager_chooser_append(
	gui_file_manager_chooser*chooser,gui_file_manager_entry*entries,
	size_t count
){
	size_t visible=0;
	for(size_t index=0;index<count;index++)
		if(entries[index].type==GUI_FILE_MANAGER_ENTRY_DIRECTORY)
			entries[visible++]=entries[index];
	if(!visible)return 0;
	return gui_file_manager_model_append(&chooser->model,entries,visible);
}

static int file_manager_chooser_load(gui_file_manager*manager){
	gui_file_manager_chooser*chooser=&manager->chooser;
	gui_file_manager_entry*batch;
	size_t capacity,count;
	bool done;
	if(!(batch=calloc(GUI_FILE_MANAGER_READ_BATCH,sizeof(*batch))))return -1;
	while(chooser->model.count<GUI_FILE_MANAGER_PAGE_CAPACITY){
		capacity=GUI_FILE_MANAGER_PAGE_CAPACITY-chooser->model.count;
		if(capacity>GUI_FILE_MANAGER_READ_BATCH)
			capacity=GUI_FILE_MANAGER_READ_BATCH;
		count=0,done=false;
		if(manager->backend->directory_read(
			manager->backend_opaque,chooser->directory_handle,batch,
			capacity,&count,&done
		)<0){free(batch);return -1;}
		if(count>capacity){
			free(batch);
			errno=EPROTO;
			return -1;
		}
		if(file_manager_chooser_append(chooser,batch,count)<0){
			free(batch);
			return -1;
		}
		if(done){chooser->model.source_done=true;free(batch);return 0;}
		if(!count){free(batch);errno=EPROTO;return -1;}
	}
	chooser->model.source_done=true;
	free(batch);
	return 0;
}

static int file_manager_chooser_replace(
	gui_file_manager*manager,const char*path
){
	gui_file_manager_chooser*chooser=&manager->chooser;
	char*normalized;
	void*handle;
	int saved;
	if(!(normalized=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_normalize(
		path,normalized,GUI_FILE_MANAGER_PATH_MAX
	)<0){saved=errno;free(normalized);errno=saved;return -1;}
	if(manager->backend->directory_open(
		manager->backend_opaque,normalized,&handle
	)<0){saved=errno;free(normalized);errno=saved;return -1;}
	if(chooser->directory_handle)
		(void)manager->backend->directory_close(
			manager->backend_opaque,chooser->directory_handle
		);
	chooser->directory_handle=handle;
	strlcpy(chooser->path,normalized,sizeof(chooser->path));
	free(normalized);
	gui_file_manager_model_clear(&chooser->model);
	return file_manager_chooser_load(manager);
}

int gui_file_manager_chooser_open(gui_file_manager*manager,bool move){
	gui_file_manager_chooser*chooser;
	int result,saved;
	if(!manager){errno=EINVAL;return -1;}
	chooser=&manager->chooser;
	if(chooser->visible)return 0;
	result=file_manager_chooser_replace(manager,manager->current_path);
	if(result<0){
		saved=errno;
		gui_file_manager_chooser_cancel(manager);
		errno=saved;
		return gui_file_manager_set_error(
			manager,"open folder",manager->current_path,saved
		);
	}
	manager->confirmation=(gui_file_manager_confirmation){0};
	gui_file_manager_cancel_prompt(manager);
	gui_file_manager_clear_error(manager);
	chooser->visible=true,chooser->move=move;
	return 1;
}

int gui_file_manager_chooser_activate(
	gui_file_manager*manager,size_t index
){
	gui_file_manager_chooser*chooser=&manager->chooser;
	gui_file_manager_entry*entry;
	char*path;
	int result,saved;
	if(!manager||!chooser->visible){errno=EINVAL;return -1;}
	if(index>=chooser->model.count){errno=EINVAL;return -1;}
	entry=&chooser->model.entries[index];
	if(entry->type!=GUI_FILE_MANAGER_ENTRY_DIRECTORY){
		errno=ENOTDIR;return -1;
	}
	if(!(path=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	result=gui_file_manager_path_join(
		chooser->path,entry->name,path,GUI_FILE_MANAGER_PATH_MAX
	);
	if(result==0)result=file_manager_chooser_replace(manager,path);
	if(result<0){
		saved=errno;
		result=gui_file_manager_set_error(manager,"open directory",path,saved);
	}
	free(path);
	return result;
}

int gui_file_manager_chooser_back(gui_file_manager*manager){
	gui_file_manager_chooser*chooser=&manager->chooser;
	char*parent;
	int result,saved;
	if(!manager||!chooser->visible){errno=EINVAL;return -1;}
	if(!(parent=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_parent(
		chooser->path,parent,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(parent);return -1;}
	if(!strcmp(parent,chooser->path)){free(parent);return 0;}
	result=file_manager_chooser_replace(manager,parent);
	if(result<0){
		saved=errno;
		result=gui_file_manager_set_error(manager,"open directory",parent,saved);
	}
	free(parent);
	return result;
}

int gui_file_manager_chooser_confirm(gui_file_manager*manager){
	gui_file_manager_chooser*chooser;
	char*destination;
	bool move;
	int result;
	if(!manager){errno=EINVAL;return -1;}
	chooser=&manager->chooser;
	if(!chooser->visible){errno=EINVAL;return -1;}
	if(!(destination=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	strlcpy(destination,chooser->path,GUI_FILE_MANAGER_PATH_MAX);
	move=chooser->move;
	gui_file_manager_chooser_cancel(manager);
	result=move?gui_file_manager_move_selection(manager,destination):
		gui_file_manager_copy_selection(manager,destination);
	free(destination);
	return result;
}

void gui_file_manager_chooser_cancel(gui_file_manager*manager){
	gui_file_manager_chooser*chooser;
	if(!manager)return;
	chooser=&manager->chooser;
	if(chooser->directory_handle)
		(void)manager->backend->directory_close(
			manager->backend_opaque,chooser->directory_handle
		);
	*chooser=(gui_file_manager_chooser){0};
}
