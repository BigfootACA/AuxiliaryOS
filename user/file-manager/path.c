/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/file-manager.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>

#define FILE_MANAGER_HISTORY_INITIAL_CAPACITY 16U

static int file_manager_copy_text(
	char*output,size_t output_size,const char*text,size_t length
){
	if(length>=output_size){errno=ENAMETOOLONG;return -1;}
	memcpy(output,text,length);
	output[length]='\0';
	return 0;
}

static bool file_manager_last_is_parent(
	const char*output,size_t length,bool absolute
){
	size_t start=length;
	while(start>(absolute?1U:0U)&&output[start-1]!='/')start--;
	return length-start==2&&output[start]=='.'&&output[start+1]=='.';
}

static void file_manager_pop_component(
	char*output,size_t*length,bool absolute
){
	size_t minimum=absolute?1U:0U;
	while(*length>minimum&&output[*length-1]!='/')(*length)--;
	if(*length>minimum)(*length)--;
}

static int file_manager_append_component(
	char*output,size_t output_size,size_t*length,bool absolute,
	const char*component,size_t component_length
){
	bool slash=*length>(absolute?1U:0U);
	if(component_length>SIZE_MAX-*length-(slash?1U:0U)||
		*length+component_length+(slash?1U:0U)>=output_size){
		errno=ENAMETOOLONG;
		return -1;
	}
	if(slash)output[(*length)++]='/';
	memcpy(output+*length,component,component_length);
	*length+=component_length;
	return 0;
}

int gui_file_manager_path_normalize(
	const char*path,char*output,size_t output_size
){
	char*copy;
	size_t input_length,at=0,length=0;
	bool absolute;
	int result=0;
	if(!path||!output||!output_size||!path[0]){errno=EINVAL;return -1;}
	input_length=strnlen(path,GUI_FILE_MANAGER_PATH_MAX);
	if(input_length>=GUI_FILE_MANAGER_PATH_MAX){errno=ENAMETOOLONG;return -1;}
	if(!(copy=malloc(input_length+1)))return -1;
	memcpy(copy,path,input_length+1);
	absolute=copy[0]=='/';
	if(absolute){
		if(output_size<2){result=-1;errno=ENAMETOOLONG;goto out;}
		output[length++]='/';
	}
	while(at<input_length){
		size_t start,component_length;
		while(at<input_length&&copy[at]=='/')at++;
		start=at;
		while(at<input_length&&copy[at]!='/')at++;
		component_length=at-start;
		if(!component_length||
			(component_length==1&&copy[start]=='.'))continue;
		if(component_length==2&&copy[start]=='.'&&copy[start+1]=='.'){
			if(length>(absolute?1U:0U)&&
				!file_manager_last_is_parent(output,length,absolute)){
				file_manager_pop_component(output,&length,absolute);
				continue;
			}
			if(absolute)continue;
		}
		if(file_manager_append_component(
			output,output_size,&length,absolute,copy+start,component_length
		)<0){result=-1;goto out;}
	}
	if(!length){
		if(output_size<2){result=-1;errno=ENAMETOOLONG;goto out;}
		output[length++]='.';
	}
	output[length]='\0';
out:
	free(copy);
	return result;
}

int gui_file_manager_path_join(
	const char*directory,const char*name,char*output,size_t output_size
){
	char*combined;
	size_t directory_length,name_length,total;
	int result;
	if(!directory||!name||!output||!output_size||!name[0]){errno=EINVAL;return -1;}
	if(name[0]=='/')return gui_file_manager_path_normalize(name,output,output_size);
	directory_length=strnlen(directory,GUI_FILE_MANAGER_PATH_MAX);
	name_length=strnlen(name,GUI_FILE_MANAGER_PATH_MAX);
	if(directory_length>=GUI_FILE_MANAGER_PATH_MAX||name_length>=GUI_FILE_MANAGER_PATH_MAX||
		directory_length>SIZE_MAX-name_length-2){errno=ENAMETOOLONG;return -1;}
	total=directory_length+name_length+2;
	if(total>GUI_FILE_MANAGER_PATH_MAX){errno=ENAMETOOLONG;return -1;}
	if(!(combined=malloc(total)))return -1;
	memcpy(combined,directory,directory_length);
	combined[directory_length]='/';
	memcpy(combined+directory_length+1,name,name_length+1);
	result=gui_file_manager_path_normalize(combined,output,output_size);
	free(combined);
	return result;
}

int gui_file_manager_path_parent(
	const char*path,char*output,size_t output_size
){
	char*normalized;
	size_t length,minimum;
	int result;
	if(!path||!output||!output_size){errno=EINVAL;return -1;}
	if(!(normalized=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_normalize(
		path,normalized,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(normalized);return -1;}
	length=strlen(normalized);
	minimum=normalized[0]=='/'?1U:0U;
	if((length==1&&normalized[0]=='/')||!strcmp(normalized,".")){
		result=file_manager_copy_text(output,output_size,normalized,length);
		free(normalized);
		return result;
	}
	file_manager_pop_component(normalized,&length,normalized[0]=='/');
	if(!length)normalized[length++]='.';
	if(length<minimum)length=minimum;
	normalized[length]='\0';
	result=file_manager_copy_text(output,output_size,normalized,length);
	free(normalized);
	return result;
}

size_t gui_file_manager_breadcrumb_count(const char*path){
	char*normalized;
	size_t count=0,at=0;
	if(!path||(normalized=malloc(GUI_FILE_MANAGER_PATH_MAX))==NULL)return 0;
	if(gui_file_manager_path_normalize(
		path,normalized,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(normalized);return 0;}
	if(normalized[0]=='/')count++,at=1;
	while(normalized[at]){
		while(normalized[at]=='/')at++;
		if(!normalized[at])break;
		count++;
		while(normalized[at]&&normalized[at]!='/')at++;
	}
	free(normalized);
	return count;
}

int gui_file_manager_breadcrumb(
	const char*path,size_t index,char*label,size_t label_size,
	char*target,size_t target_size
){
	char*normalized;
	size_t at=0,current=0,start,end,target_end;
	bool absolute;
	int result=-1;
	if(!path||!label||!label_size||!target||!target_size){errno=EINVAL;return -1;}
	if(!(normalized=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_normalize(
		path,normalized,GUI_FILE_MANAGER_PATH_MAX
	)<0)goto out;
	absolute=normalized[0]=='/';
	if(absolute){
		if(index==0){
			if(file_manager_copy_text(label,label_size,"/",1)<0||
				file_manager_copy_text(target,target_size,"/",1)<0)goto out;
			result=0;
			goto out;
		}
		current=1,at=1;
	}
	while(normalized[at]){
		while(normalized[at]=='/')at++;
		if(!normalized[at])break;
		start=at;
		while(normalized[at]&&normalized[at]!='/')at++;
		end=at;
		if(current++!=index)continue;
		target_end=end;
		if(file_manager_copy_text(label,label_size,normalized+start,end-start)<0||
			file_manager_copy_text(target,target_size,normalized,target_end)<0)goto out;
		result=0;
		goto out;
	}
	errno=ERANGE;
out:
	free(normalized);
	return result;
}

void gui_file_manager_history_init(gui_file_manager_history*history){
	if(history)*history=(gui_file_manager_history){0};
}

void gui_file_manager_history_destroy(gui_file_manager_history*history){
	if(!history)return;
	for(size_t index=0;index<history->count;index++)free(history->paths[index]);
	free(history->paths);
	*history=(gui_file_manager_history){0};
}

static int file_manager_history_reserve(
	gui_file_manager_history*history,size_t needed
){
	char**paths;
	size_t capacity;
	if(needed<=history->capacity)return 0;
	capacity=history->capacity?:FILE_MANAGER_HISTORY_INITIAL_CAPACITY;
	while(capacity<needed){
		if(capacity>SIZE_MAX/2){capacity=needed;break;}
		capacity*=2;
	}
	if(capacity>SIZE_MAX/sizeof(*paths)){errno=EOVERFLOW;return -1;}
	if(!(paths=realloc(history->paths,capacity*sizeof(*paths))))return -1;
	history->paths=paths;
	history->capacity=capacity;
	return 0;
}

int gui_file_manager_history_push(
	gui_file_manager_history*history,const char*path
){
	char*normalized,*owned;
	size_t append,length;
	if(!history||!path){errno=EINVAL;return -1;}
	if(history->count>history->capacity||
		(history->count&&(!history->paths||history->current>=history->count))){
		errno=EINVAL;
		return -1;
	}
	if(!(normalized=malloc(GUI_FILE_MANAGER_PATH_MAX)))return -1;
	if(gui_file_manager_path_normalize(
		path,normalized,GUI_FILE_MANAGER_PATH_MAX
	)<0){free(normalized);return -1;}
	if(history->count&&history->current<history->count&&
		!strcmp(history->paths[history->current],normalized)){
		free(normalized);
		return 0;
	}
	length=strlen(normalized)+1;
	if(!(owned=malloc(length))){free(normalized);return -1;}
	memcpy(owned,normalized,length);
	free(normalized);
	append=history->count&&history->current+1<history->count?
		history->current+1:history->count;
	if(append==SIZE_MAX||file_manager_history_reserve(history,append+1)<0){
		free(owned);
		if(append==SIZE_MAX)errno=EOVERFLOW;
		return -1;
	}
	for(size_t index=append;index<history->count;index++)
		free(history->paths[index]);
	history->paths[append]=owned;
	history->current=append;
	history->count=append+1;
	return 1;
}

const char*gui_file_manager_history_back(gui_file_manager_history*history){
	if(!history||!history->count||!history->current)return NULL;
	return history->paths[--history->current];
}

const char*gui_file_manager_history_forward(gui_file_manager_history*history){
	if(!history||history->current+1>=history->count)return NULL;
	return history->paths[++history->current];
}

const char*gui_file_manager_history_current(
	const gui_file_manager_history*history
){
	if(!history||!history->count||history->current>=history->count)return NULL;
	return history->paths[history->current];
}
