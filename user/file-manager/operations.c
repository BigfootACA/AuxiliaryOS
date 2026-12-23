/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

static int file_manager_validate_name(const char*name){
	size_t length;
	if(!name||!name[0]){errno=EINVAL;return -1;}
	length=strnlen(name,GUI_FILE_MANAGER_NAME_MAX);
	if(length>=GUI_FILE_MANAGER_NAME_MAX){errno=ENAMETOOLONG;return -1;}
	if((length==1&&!strcmp(name,"."))||(length==2&&!strcmp(name,".."))||
		strchr(name,'/')){errno=EINVAL;return -1;}
	return 0;
}

static int file_manager_selected_index(
	const gui_file_manager_model*model,size_t*index
){
	size_t found=SIZE_MAX;
	if(!model||!index){errno=EINVAL;return -1;}
	for(size_t at=0;at<model->count;at++)if(model->entries[at].selected){
		if(found!=SIZE_MAX){errno=EINVAL;return -1;}
		found=at;
	}
	if(found==SIZE_MAX){errno=ENOENT;return -1;}
	*index=found;
	return 0;
}

bool gui_file_manager_confirmation_contains(
	const gui_file_manager_confirmation*confirmation,size_t index
){
	if(!confirmation||index>=GUI_FILE_MANAGER_PAGE_CAPACITY)return false;
	return (confirmation->selection[index/32U]&(UINT32_C(1)<<(index%32U)))!=0;
}

static int file_manager_selected_path(
	const gui_file_manager*manager,size_t index,char*path,size_t path_size
){
	if(index>=manager->model.count){errno=ERANGE;return -1;}
	return gui_file_manager_path_join(
		manager->current_path,manager->model.entries[index].name,path,path_size
	);
}

static int file_manager_operation_error(
	gui_file_manager*manager,const char*operation,const char*path
){
	return gui_file_manager_set_error(manager,operation,path,errno);
}

/* A source left under another name is reported there, the only way to find it. */
static int file_manager_rename_error(
	gui_file_manager*manager,bool move,const char*source,const char*left
){
	if(left[0])return file_manager_operation_error(
		manager,move?"move left the file at":"rename left the file at",left
	);
	return file_manager_operation_error(manager,move?"move":"rename",source);
}

static bool file_manager_path_is_descendant(
	const char*path,const char*directory
){
	size_t length=strlen(directory);
	return !strncmp(path,directory,length)&&path[length]=='/';
}

static bool file_manager_has_suffix(const char*path,const char*suffix){
	size_t path_length=strlen(path),suffix_length=strlen(suffix);
	return path_length>suffix_length&&
		!strcasecmp(path+path_length-suffix_length,suffix);
}

bool gui_file_manager_path_mountable(const char*path){
	if(!path)return false;
	if(!strncmp(path,"/dev/",5))return true;
	return file_manager_has_suffix(path,".img")||
		file_manager_has_suffix(path,".raw")||
		file_manager_has_suffix(path,".iso");
}

int gui_file_manager_mount_selected(gui_file_manager*manager){
	size_t index;
	char*path;
	int result;
	if(!manager){errno=EINVAL;return -1;}
	if(!manager->backend->run_action){errno=EOPNOTSUPP;return -1;}
	if(file_manager_selected_index(&manager->model,&index)<0)return -1;
	if(!(path=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	result=file_manager_selected_path(
		manager,index,path,GUI_FILE_MANAGER_PATH_MAX
	);
	if(result==0&&!gui_file_manager_path_mountable(path)){
		errno=EINVAL;
		result=file_manager_operation_error(manager,"mount",path);
	}
	if(result==0){
		result=manager->backend->run_action(
			manager->backend_opaque,path,GUI_FILE_MANAGER_BACKEND_MOUNT
		);
		if(result<0)
			result=file_manager_operation_error(manager,"mount",path);
	}
	free(path);
	return result;
}

int gui_file_manager_ramdisk(gui_file_manager*manager){
	if(!manager){errno=EINVAL;return -1;}
	if(!manager->backend->run_action){errno=EOPNOTSUPP;return -1;}
	if(manager->backend->run_action(
		manager->backend_opaque,"",GUI_FILE_MANAGER_BACKEND_RAMDISK
	)<0)return file_manager_operation_error(manager,"ramdisk","");
	return 0;
}

int gui_file_manager_create_directory(
	gui_file_manager*manager,const char*name
){
	char*path;
	int result;
	if(!manager||file_manager_validate_name(name)<0)return -1;
	if(!(path=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_join(
		manager->current_path,name,path,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(path);return -1;}
	result=manager->backend->make_directory(manager->backend_opaque,path);
	if(result<0)result=file_manager_operation_error(manager,"create directory",path);
	else result=gui_file_manager_reload_after_operation(manager);
	free(path);
	return result;
}

int gui_file_manager_rename_selection(
	gui_file_manager*manager,const char*name
){
	char*source=NULL,*destination=NULL,*left=NULL;
	size_t index;
	int result;
	if(!manager||file_manager_validate_name(name)<0)return -1;
	if(file_manager_selected_index(&manager->model,&index)<0)return -1;
	if(!(source=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(destination=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(left=malloc(GUI_FILE_MANAGER_PATH_MAX))){
		free(source),free(destination),free(left);
		return -1;
	}
	if(file_manager_selected_path(
		manager,index,source,GUI_FILE_MANAGER_PATH_MAX
	)<0||gui_file_manager_path_join(
		manager->current_path,name,destination,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(source),free(destination),free(left);return -1;}
	left[0]=0;
	result=manager->backend->rename_path(
		manager->backend_opaque,source,destination,left
	);
	if(result<0)result=file_manager_rename_error(manager,false,source,left);
	else result=gui_file_manager_reload_after_operation(manager);
	free(source),free(destination),free(left);
	return result;
}

static int file_manager_copy_or_move_selection(
	gui_file_manager*manager,const char*destination,bool move
){
	char*directory=NULL,*source=NULL,*target=NULL,*left=NULL;
	int result=0;
	if(!manager||!destination||!destination[0]){errno=EINVAL;return -1;}
	if(!manager->model.selected_count){errno=ENOENT;return -1;}
	if(!(directory=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(source=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(target=malloc(GUI_FILE_MANAGER_PATH_MAX))||
		!(left=malloc(GUI_FILE_MANAGER_PATH_MAX))){
		free(directory),free(source),free(target),free(left);
		return -1;
	}
	if(gui_file_manager_path_normalize(
		destination,directory,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(directory),free(source),free(target),free(left);return -1;}
	for(size_t index=0;index<manager->model.count;index++){
		gui_file_manager_entry*entry=&manager->model.entries[index];
		if(!entry->selected)continue;
		if(file_manager_selected_path(
			manager,index,source,GUI_FILE_MANAGER_PATH_MAX
		)<0||gui_file_manager_path_join(
			directory,entry->name,target,GUI_FILE_MANAGER_PATH_MAX
		)<0){result=-1;break;}
		if(entry->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY&&
			file_manager_path_is_descendant(target,source)){
			errno=EINVAL;
			result=file_manager_operation_error(
				manager,move?"move":"copy",source
			);
			break;
		}
		left[0]=0;
		if(move){
			result=manager->backend->rename_path(
				manager->backend_opaque,source,target,left
			);
			if(result<0&&errno==EXDEV&&!left[0]){
				result=manager->backend->copy_path(
					manager->backend_opaque,source,target,entry->type
				);
				if(result==0)result=manager->backend->remove_path(
					manager->backend_opaque,source,entry->type
				);
			}
		}else result=manager->backend->copy_path(
			manager->backend_opaque,source,target,entry->type
		);
		if(result<0){
			result=move?file_manager_rename_error(manager,true,source,left):
				file_manager_operation_error(manager,"copy",source);
			break;
		}
	}
	if(result==0)result=gui_file_manager_reload_after_operation(manager);
	free(directory),free(source),free(target),free(left);
	return result;
}

int gui_file_manager_copy_selection(
	gui_file_manager*manager,const char*destination
){
	return file_manager_copy_or_move_selection(manager,destination,false);
}

int gui_file_manager_move_selection(
	gui_file_manager*manager,const char*destination
){
	return file_manager_copy_or_move_selection(manager,destination,true);
}

int gui_file_manager_request_delete(gui_file_manager*manager){
	if(!manager||!manager->model.selected_count){errno=ENOENT;return -1;}
	manager->confirmation=(gui_file_manager_confirmation){
		.visible=true,
		.token=manager->next_confirmation_token++,
		.generation=manager->model.generation,
		.count=manager->model.selected_count,
	};
	if(!manager->confirmation.token)
		manager->confirmation.token=manager->next_confirmation_token++;
	for(size_t index=0;index<manager->model.count;index++)
		if(manager->model.entries[index].selected)
			manager->confirmation.selection[index/32U]|=
				UINT32_C(1)<<(index%32U);
	return 1;
}

int gui_file_manager_confirm_delete(
	gui_file_manager*manager,uint64_t token
){
	char*path;
	int result=0,saved;
	if(!manager||!manager->confirmation.visible||
		token!=manager->confirmation.token||
		manager->model.generation!=manager->confirmation.generation){
		errno=EINVAL;
		return -1;
	}
	if(!(path=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	for(size_t index=0;index<manager->model.count;index++){
		gui_file_manager_entry*entry=&manager->model.entries[index];
		if(!gui_file_manager_confirmation_contains(&manager->confirmation,index))continue;
		if(file_manager_selected_path(
			manager,index,path,GUI_FILE_MANAGER_PATH_MAX
		)<0){result=-1;break;}
		result=manager->backend->remove_path(
			manager->backend_opaque,path,entry->type
		);
		if(result<0){
			saved=errno;
			result=gui_file_manager_set_error(manager,"delete",path,saved);
			break;
		}
	}
	free(path);
	if(result==0)result=gui_file_manager_reload_after_operation(manager);
	return result;
}

void gui_file_manager_cancel_confirmation(gui_file_manager*manager){
	if(manager)manager->confirmation=(gui_file_manager_confirmation){0};
}
