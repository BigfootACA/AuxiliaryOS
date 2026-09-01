/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<gui/file-manager.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>

static gui_file_manager_model model;
static gui_file_manager_entry capacity_entries[GUI_FILE_MANAGER_PAGE_CAPACITY];
static gui_file_manager manager;
static uint8_t render_pixels[320*200*4];

static gui_file_manager_entry make_entry(
	const char*name,gui_file_manager_entry_type type,
	uint64_t size,int64_t modified,uint64_t order
){
	gui_file_manager_entry entry={
		.type=type,
		.size=size,
		.modified=modified,
		.order=order,
	};
	strlcpy(entry.name,name,sizeof(entry.name));
	return entry;
}

static void test_sorting(void){
	gui_file_manager_entry entries[]={
		make_entry("zeta",GUI_FILE_MANAGER_ENTRY_FILE,2,30,0),
		make_entry("Folder",GUI_FILE_MANAGER_ENTRY_DIRECTORY,90,10,1),
		make_entry("alpha",GUI_FILE_MANAGER_ENTRY_SYMLINK,4,40,2),
		make_entry("Beta",GUI_FILE_MANAGER_ENTRY_FILE,1,20,3),
	};
	gui_file_manager_model_init(&model);
	file_manager_test_check(gui_file_manager_model_append(
		&model,entries,sizeof(entries)/sizeof(entries[0])
	)==4&&!strcmp(model.entries[0].name,"Folder")&&
		!strcmp(model.entries[1].name,"alpha"),
		"name sort keeps folders first and compares names without case");
	file_manager_test_check(gui_file_manager_model_sort(
		&model,GUI_FILE_MANAGER_SORT_SIZE,GUI_FILE_MANAGER_SORT_ASCENDING
	)==0&&!strcmp(model.entries[0].name,"Folder")&&
		!strcmp(model.entries[1].name,"Beta"),
		"size sort orders non-directory entries by size");
	file_manager_test_check(gui_file_manager_model_sort(
		&model,GUI_FILE_MANAGER_SORT_TYPE,GUI_FILE_MANAGER_SORT_DESCENDING
	)==0&&!strcmp(model.entries[0].name,"Folder")&&
		model.entries[1].type==GUI_FILE_MANAGER_ENTRY_SYMLINK,
		"type sort supports descending order while retaining folders first");
	file_manager_test_check(gui_file_manager_model_sort(
		&model,GUI_FILE_MANAGER_SORT_MODIFIED,GUI_FILE_MANAGER_SORT_DESCENDING
	)==0&&!strcmp(model.entries[1].name,"alpha"),
		"modified-time sort supports descending order");
}

static void test_hidden_and_capacity(void){
	gui_file_manager_entry hidden[]={
		make_entry(".hidden",GUI_FILE_MANAGER_ENTRY_FILE,0,0,0),
		make_entry("visible",GUI_FILE_MANAGER_ENTRY_FILE,0,0,1),
	};
	gui_file_manager_entry extra=make_entry(
		"overflow",GUI_FILE_MANAGER_ENTRY_FILE,0,0,999
	);
	gui_file_manager_model_init(&model);
	file_manager_test_check(gui_file_manager_model_append(&model,hidden,2)==1&&
		model.count==1&&!strcmp(model.entries[0].name,"visible"),
		"model omits hidden names by default");
	gui_file_manager_model_init(&model);
	model.show_hidden=true;
	file_manager_test_check(gui_file_manager_model_append(&model,hidden,2)==2&&
		model.count==2,"model includes hidden names when requested");
	gui_file_manager_model_init(&model);
	for(size_t index=0;index<GUI_FILE_MANAGER_PAGE_CAPACITY;index++){
		char name[32];
		snprintf(name,sizeof(name),"entry-%03zu",index);
		capacity_entries[index]=make_entry(
			name,GUI_FILE_MANAGER_ENTRY_FILE,index,(int64_t)index,index
		);
	}
	file_manager_test_check(gui_file_manager_model_append(
		&model,capacity_entries,GUI_FILE_MANAGER_PAGE_CAPACITY
	)==GUI_FILE_MANAGER_PAGE_CAPACITY,"model accepts exactly one bounded page");
	errno=0;
	file_manager_test_check(gui_file_manager_model_append(&model,&extra,1)<0&&
		errno==ENOSPC&&model.count==GUI_FILE_MANAGER_PAGE_CAPACITY,
		"model rejects entries beyond the resident page capacity atomically");
	memset(extra.name,'x',sizeof(extra.name));
	gui_file_manager_model_init(&model);
	errno=0;
	file_manager_test_check(gui_file_manager_model_append(&model,&extra,1)<0&&
		errno==ENAMETOOLONG,"model rejects unterminated backend names");
}

static void test_selection_and_scroll(void){
	gui_file_manager_entry entries[6];
	gui_file_manager_model_init(&model);
	for(size_t index=0;index<6;index++){
		char name[16];
		snprintf(name,sizeof(name),"item-%zu",index);
		entries[index]=make_entry(
			name,GUI_FILE_MANAGER_ENTRY_FILE,index,0,index
		);
	}
	gui_file_manager_model_append(&model,entries,6);
	file_manager_test_check(gui_file_manager_model_select(
		&model,1,GUI_FILE_MANAGER_SELECT_REPLACE
	)>0&&model.selected_count==1&&model.entries[1].selected&&
		model.selection_anchor==1&&model.selection_cursor==1,
		"replace selection chooses one entry");
	file_manager_test_check(gui_file_manager_model_select(
		&model,3,GUI_FILE_MANAGER_SELECT_RANGE
	)>0&&model.selected_count==3&&model.entries[1].selected&&
		model.entries[3].selected&&model.selection_anchor==1&&
		model.selection_cursor==3,"range selection keeps its anchor and advances its cursor");
	file_manager_test_check(gui_file_manager_model_select(
		&model,2,GUI_FILE_MANAGER_SELECT_TOGGLE
	)>0&&model.selected_count==2&&!model.entries[2].selected&&
		model.selection_cursor==2,
		"toggle selection changes one entry without clearing others");
	file_manager_test_check(gui_file_manager_model_select_all(&model)>0&&
		model.selected_count==model.count&&model.selection_anchor==2&&
		model.selection_cursor==2&&gui_file_manager_model_select_all(&model)==0,
		"select all preserves a valid cursor and is idempotent");
	gui_scroll_set_extents(&model.scroll,100,1000,100,100);
	file_manager_test_check(gui_file_manager_model_scroll(&model,0,240)==0&&
		model.scroll.offset_y==240,"model uses the bounded 64-bit scroll helper");
	gui_file_manager_model_clear_selection(&model);
	file_manager_test_check(!model.selected_count&&
		model.selection_anchor==SIZE_MAX&&model.selection_cursor==SIZE_MAX,
		"clear selection resets the complete multi-selection set");
}

static void test_rendering(void){
	gui_canvas canvas;
	gui_theme theme;
	gui_rect frame={0,0,320,200},damage;
	gui_file_manager_entry entries[]={
		make_entry("Documents",GUI_FILE_MANAGER_ENTRY_DIRECTORY,0,10,0),
		make_entry("notes.txt",GUI_FILE_MANAGER_ENTRY_FILE,1234,20,1),
	};
	memset(&manager,0,sizeof(manager));
	gui_file_manager_model_init(&manager.model);
	strcpy(manager.current_path,"/home/root");
	gui_file_manager_model_append(&manager.model,entries,2);
	gui_file_manager_model_select(&manager.model,1,GUI_FILE_MANAGER_SELECT_REPLACE);
	gui_theme_default(&theme);
	file_manager_test_check(gui_canvas_init(
		&canvas,render_pixels,sizeof(render_pixels),320,200,320*4,
		GUI_PIXEL_ARGB8888
	)==0&&gui_file_manager_render(
		&manager,&canvas,&frame,gui_font_builtin(),&theme
	)==0&&gui_canvas_take_damage(&canvas,&damage),
		"list view renders entries and reports canvas damage");
	manager.model.view_mode=GUI_FILE_MANAGER_VIEW_GRID;
	manager.confirmation=(gui_file_manager_confirmation){
		.visible=true,
		.token=42,
		.count=1,
	};
	file_manager_test_check(gui_file_manager_render(
		&manager,&canvas,&frame,gui_font_builtin(),&theme
	)==0,"grid view and confirmation state render successfully");
	manager.confirmation.visible=false;
	manager.error=(gui_file_manager_error){.visible=true,.code=EACCES};
	strcpy(manager.error.operation,"copy");
	strcpy(manager.error.path,"/protected");
	file_manager_test_check(gui_file_manager_render(
		&manager,&canvas,&frame,gui_font_builtin(),&theme
	)==0,"backend error state renders as a bounded dialog");
	manager.error.visible=false;
	manager.prompt.visible=true;
	manager.prompt.action=GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION;
	strcpy(manager.prompt.text,"/home/root/Documents");
	file_manager_test_check(gui_text_edit_init(
		&manager.prompt.edit,manager.prompt.text,sizeof(manager.prompt.text),
		strlen(manager.prompt.text)
	)==0&&gui_file_manager_render(
		&manager,&canvas,&frame,gui_font_builtin(),&theme
	)==0,"location prompts render their editable path and cursor");
}

void file_manager_model_selftest(void){
	test_sorting();
	test_hidden_and_capacity();
	test_selection_and_scroll();
	test_rendering();
}
