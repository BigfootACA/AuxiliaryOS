/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/file-manager.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

static unsigned char file_manager_fold(unsigned char value){
	return value>='A'&&value<='Z'?(unsigned char)(value-'A'+'a'):value;
}

static int file_manager_name_compare(const char*left,const char*right){
	size_t at=0;
	while(left[at]&&right[at]){
		unsigned char first=file_manager_fold((unsigned char)left[at]);
		unsigned char second=file_manager_fold((unsigned char)right[at]);
		if(first!=second)return first<second?-1:1;
		at++;
	}
	if(left[at]!=right[at])return left[at]?1:-1;
	return strcmp(left,right);
}

static unsigned file_manager_type_rank(gui_file_manager_entry_type type){
	switch(type){
	case GUI_FILE_MANAGER_ENTRY_DIRECTORY:return 0;
	case GUI_FILE_MANAGER_ENTRY_FILE:return 1;
	case GUI_FILE_MANAGER_ENTRY_SYMLINK:return 2;
	case GUI_FILE_MANAGER_ENTRY_DEVICE:return 3;
	case GUI_FILE_MANAGER_ENTRY_FIFO:return 4;
	case GUI_FILE_MANAGER_ENTRY_SOCKET:return 5;
	case GUI_FILE_MANAGER_ENTRY_UNKNOWN:return 6;
	}
	return 7;
}

static int file_manager_unsigned_compare(uint64_t left,uint64_t right){
	return left<right?-1:left>right?1:0;
}

static int file_manager_signed_compare(int64_t left,int64_t right){
	return left<right?-1:left>right?1:0;
}

static int file_manager_entry_compare(
	const gui_file_manager_entry*left,const gui_file_manager_entry*right,
	gui_file_manager_sort_field field,gui_file_manager_sort_direction direction
){
	unsigned left_type=file_manager_type_rank(left->type);
	unsigned right_type=file_manager_type_rank(right->type);
	int result=0;
	if((left->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY)!=
		(right->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY))
		return left->type==GUI_FILE_MANAGER_ENTRY_DIRECTORY?-1:1;
	switch(field){
	case GUI_FILE_MANAGER_SORT_NAME:
		result=file_manager_name_compare(left->name,right->name);
		break;
	case GUI_FILE_MANAGER_SORT_SIZE:
		result=file_manager_unsigned_compare(left->size,right->size);
		break;
	case GUI_FILE_MANAGER_SORT_TYPE:
		result=left_type<right_type?-1:left_type>right_type?1:0;
		break;
	case GUI_FILE_MANAGER_SORT_MODIFIED:
		result=file_manager_signed_compare(left->modified,right->modified);
		break;
	}
	if(result&&direction==GUI_FILE_MANAGER_SORT_DESCENDING)result=-result;
	if(!result)result=file_manager_name_compare(left->name,right->name);
	if(!result)result=file_manager_unsigned_compare(left->order,right->order);
	return result;
}

void gui_file_manager_model_init(gui_file_manager_model*model){
	if(!model)return;
	*model=(gui_file_manager_model){
		.selection_anchor=SIZE_MAX,
		.selection_cursor=SIZE_MAX,
		.sort_field=GUI_FILE_MANAGER_SORT_NAME,
		.sort_direction=GUI_FILE_MANAGER_SORT_ASCENDING,
		.view_mode=GUI_FILE_MANAGER_VIEW_LIST,
	};
	gui_scroll_init(&model->scroll);
}

void gui_file_manager_model_clear(gui_file_manager_model*model){
	gui_file_manager_sort_field field;
	gui_file_manager_sort_direction direction;
	gui_file_manager_view_mode view;
	bool hidden;
	uint64_t page_start,generation;
	if(!model)return;
	field=model->sort_field,direction=model->sort_direction;
	view=model->view_mode,hidden=model->show_hidden;
	page_start=model->page_start,generation=model->generation+1;
	*model=(gui_file_manager_model){
		.selection_anchor=SIZE_MAX,
		.selection_cursor=SIZE_MAX,
		.sort_field=field,
		.sort_direction=direction,
		.view_mode=view,
		.show_hidden=hidden,
		.page_start=page_start,
		.generation=generation,
	};
	gui_scroll_init(&model->scroll);
}

int gui_file_manager_model_sort(
	gui_file_manager_model*model,gui_file_manager_sort_field field,
	gui_file_manager_sort_direction direction
){
	if(!model||field>GUI_FILE_MANAGER_SORT_MODIFIED||
		direction>GUI_FILE_MANAGER_SORT_DESCENDING){errno=EINVAL;return -1;}
	for(size_t index=1;index<model->count;index++){
		gui_file_manager_entry entry=model->entries[index];
		size_t target=index;
		while(target&&file_manager_entry_compare(
			&model->entries[target-1],&entry,field,direction
		)>0){
			model->entries[target]=model->entries[target-1];
			target--;
		}
		model->entries[target]=entry;
	}
	model->sort_field=field,model->sort_direction=direction;
	model->selection_anchor=SIZE_MAX,model->selection_cursor=SIZE_MAX;
	model->generation++;
	return 0;
}

int gui_file_manager_model_append(
	gui_file_manager_model*model,const gui_file_manager_entry*entries,size_t count
){
	size_t visible=0;
	if(!model||(!entries&&count)){errno=EINVAL;return -1;}
	for(size_t index=0;index<count;index++){
		if(!memchr(entries[index].name,'\0',sizeof(entries[index].name))){
			errno=ENAMETOOLONG;
			return -1;
		}
		if(!strcmp(entries[index].name,".")||!strcmp(entries[index].name,".."))continue;
		if(entries[index].name[0]=='.'&&!model->show_hidden)continue;
		visible++;
	}
	if(visible>GUI_FILE_MANAGER_PAGE_CAPACITY-model->count){errno=ENOSPC;return -1;}
	for(size_t index=0;index<count;index++){
		if(!strcmp(entries[index].name,".")||!strcmp(entries[index].name,"..")||
			(entries[index].name[0]=='.'&&!model->show_hidden))continue;
		model->entries[model->count]=entries[index];
		if(model->entries[model->count].selected)model->selected_count++;
		model->count++;
	}
	if(gui_file_manager_model_sort(
		model,model->sort_field,model->sort_direction
	)<0)return -1;
	model->generation++;
	return (int)visible;
}

void gui_file_manager_model_clear_selection(gui_file_manager_model*model){
	if(!model)return;
	for(size_t index=0;index<model->count;index++)model->entries[index].selected=false;
	model->selected_count=0;
	model->selection_anchor=SIZE_MAX,model->selection_cursor=SIZE_MAX;
}

int gui_file_manager_model_select(
	gui_file_manager_model*model,size_t index,
	gui_file_manager_selection_mode mode
){
	size_t first,last;
	if(!model||index>=model->count||mode>GUI_FILE_MANAGER_SELECT_RANGE){
		errno=EINVAL;
		return -1;
	}
	if(mode==GUI_FILE_MANAGER_SELECT_REPLACE){
		gui_file_manager_model_clear_selection(model);
		model->entries[index].selected=true;
		model->selected_count=1;
		model->selection_anchor=index,model->selection_cursor=index;
	}else if(mode==GUI_FILE_MANAGER_SELECT_TOGGLE){
		model->entries[index].selected=!model->entries[index].selected;
		if(model->entries[index].selected)model->selected_count++;
		else model->selected_count--;
		model->selection_anchor=index,model->selection_cursor=index;
	}else{
		if(model->selection_anchor==SIZE_MAX||model->selection_anchor>=model->count)
			return gui_file_manager_model_select(
				model,index,GUI_FILE_MANAGER_SELECT_REPLACE
			);
		first=model->selection_anchor<index?model->selection_anchor:index;
		last=model->selection_anchor>index?model->selection_anchor:index;
		for(size_t at=0;at<model->count;at++)
			model->entries[at].selected=at>=first&&at<=last;
		model->selected_count=last-first+1;
		model->selection_cursor=index;
	}
	model->generation++;
	return 1;
}

int gui_file_manager_model_select_all(gui_file_manager_model*model){
	if(!model){errno=EINVAL;return -1;}
	if(!model->count||model->selected_count==model->count)return 0;
	for(size_t index=0;index<model->count;index++)model->entries[index].selected=true;
	model->selected_count=model->count;
	if(model->selection_cursor>=model->count)model->selection_cursor=0;
	model->selection_anchor=model->selection_cursor;
	model->generation++;
	return 1;
}

int gui_file_manager_model_scroll(
	gui_file_manager_model*model,int64_t x,int64_t y
){
	if(!model){errno=EINVAL;return -1;}
	return gui_scroll_by(&model->scroll,x,y);
}
