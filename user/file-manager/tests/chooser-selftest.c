/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../file-manager-private.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct chooser_mock chooser_mock;
typedef struct chooser_handle chooser_handle;
typedef struct chooser_listing chooser_listing;

struct chooser_listing{
	const char*name;
	gui_file_manager_entry_type type;
};

struct chooser_handle{
	size_t index;
	char path[GUI_FILE_MANAGER_PATH_MAX];
};

struct chooser_mock{
	unsigned open_count;
	unsigned close_count;
	unsigned copy_count;
	unsigned mount_actions;
	unsigned ramdisk_actions;
	char mount_path[GUI_FILE_MANAGER_PATH_MAX];
	char copy_destination[GUI_FILE_MANAGER_PATH_MAX];
	char ramdisk_path[GUI_FILE_MANAGER_PATH_MAX];
	bool fail_next_open;
	int run_error;
};

#define CHOOSER_LARGE_BATCHES 9U
#define CHOOSER_LARGE_DIRS_PER_BATCH 30U
#define CHOOSER_LARGE_ENTRIES (CHOOSER_LARGE_BATCHES*32U)
#define CHOOSER_LARGE_DIRS \
	(CHOOSER_LARGE_BATCHES*CHOOSER_LARGE_DIRS_PER_BATCH)

static char chooser_large_names[CHOOSER_LARGE_DIRS][16];
static chooser_listing chooser_large[CHOOSER_LARGE_ENTRIES];

static const chooser_listing chooser_src[]={
	{"backup",GUI_FILE_MANAGER_ENTRY_DIRECTORY},
	{"notes.txt",GUI_FILE_MANAGER_ENTRY_FILE},
	{"disk.img",GUI_FILE_MANAGER_ENTRY_FILE},
};
static const chooser_listing chooser_backup[]={
	{"inner",GUI_FILE_MANAGER_ENTRY_DIRECTORY},
};

static chooser_mock mock;
static gui_file_manager manager;

static void chooser_pick_listing(
	const char*path,
	const chooser_listing**entries,
	size_t*count
){
	if(!strcmp(path,"/src")){
		*entries=chooser_src,*count=sizeof(chooser_src)/sizeof(*chooser_src);
	}else if(!strcmp(path,"/src/backup")){
		*entries=chooser_backup,*count=sizeof(chooser_backup)/sizeof(*chooser_backup);
	}else if(!strcmp(path,"/large")){
		*entries=chooser_large,*count=CHOOSER_LARGE_ENTRIES;
	}else *entries=NULL,*count=0;
}

static int chooser_open(void*opaque,const char*path,void**handle){
	chooser_mock*state=opaque;
	chooser_handle*directory;
	if(state->fail_next_open){
		state->fail_next_open=false;
		errno=EACCES;
		return -1;
	}
	if(!(directory=calloc(1,sizeof(*directory))))return -1;
	state->open_count++;
	strlcpy(directory->path,path,sizeof(directory->path));
	*handle=directory;
	return 0;
}

static int chooser_read(
	void*opaque,void*handle,gui_file_manager_entry*entries,
	size_t capacity,size_t*count,bool*done
){
	const chooser_listing*listing;
	chooser_handle*directory=handle;
	size_t total,index=0;
	(void)opaque;
	chooser_pick_listing(directory->path,&listing,&total);
	*count=0;
	while(directory->index<total&&index<capacity){
		entries[index]=(gui_file_manager_entry){.type=listing[directory->index].type};
		strlcpy(entries[index].name,listing[directory->index].name,
			sizeof(entries[index].name));
		directory->index++,index++;
	}
	*count=index,*done=directory->index==total;
	return 0;
}

static int chooser_close(void*opaque,void*handle){
	chooser_mock*state=opaque;
	state->close_count++;
	free(handle);
	return 0;
}

static int chooser_copy(
	void*opaque,const char*source,const char*destination,
	gui_file_manager_entry_type type
){
	chooser_mock*state=opaque;
	(void)source,(void)type;
	state->copy_count++;
	strlcpy(state->copy_destination,destination,sizeof(state->copy_destination));
	return 0;
}

static int chooser_run(
	void*opaque,const char*path,gui_file_manager_backend_action action
){
	chooser_mock*state=opaque;
	if(state->run_error){errno=state->run_error;return -1;}
	if(action==GUI_FILE_MANAGER_BACKEND_MOUNT){
		state->mount_actions++;
		strlcpy(state->mount_path,path,sizeof(state->mount_path));
	}else{
		state->ramdisk_actions++;
		strlcpy(state->ramdisk_path,path,sizeof(state->ramdisk_path));
	}
	return 0;
}

static const gui_file_manager_backend_ops chooser_ops={
	.directory_open=chooser_open,
	.directory_read=chooser_read,
	.directory_close=chooser_close,
	.make_directory=(void*)chooser_close,
	.rename_path=(void*)chooser_close,
	.copy_path=chooser_copy,
	.move_path=(void*)chooser_close,
	.remove_path=(void*)chooser_close,
	.run_action=chooser_run,
};

static int chooser_action(
	gui_file_manager_action action,size_t index
){
	gui_file_manager_event event={.action=action,.index=index};
	return gui_file_manager_dispatch(&manager,&event);
}

static size_t chooser_entry(const char*name){
	const gui_file_manager_model*model=&manager.chooser.model;
	for(size_t index=0;index<model->count;index++)
		if(!strcmp(model->entries[index].name,name))return index;
	return SIZE_MAX;
}

static size_t manager_entry(const char*name){
	const gui_file_manager_model*model=&manager.model;
	for(size_t index=0;index<model->count;index++)
		if(!strcmp(model->entries[index].name,name))return index;
	return SIZE_MAX;
}

static void test_mountable(void){
	file_manager_test_check(gui_file_manager_path_mountable("/dev/sda1")&&
		gui_file_manager_path_mountable("/tmp/disk.IMG")&&
		gui_file_manager_path_mountable("/tmp/disk.raw")&&
		gui_file_manager_path_mountable("/tmp/disk.iso"),
		"devices and disk images are mountable");
	file_manager_test_check(!gui_file_manager_path_mountable("/tmp/notes.txt")&&
		!gui_file_manager_path_mountable("img")&&
		!gui_file_manager_path_mountable(NULL),
		"plain files and bare suffixes are not mountable");
}

static void test_browse_copy(void){
	unsigned opens;
	memset(&mock,0,sizeof(mock));
	file_manager_test_check(gui_file_manager_init(&manager,&chooser_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/src",true)==0,
		"the manager opens the mock source directory");
	manager.model.entries[manager_entry("notes.txt")].selected=true;
	manager.model.selected_count=1;
	opens=mock.open_count;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_OPEN,0)>0&&
		manager.chooser.visible&&!manager.chooser.move&&
		!strcmp(manager.chooser.path,"/src")&&
		mock.open_count==opens+1,"the copy chooser opens at the current directory");
	file_manager_test_check(chooser_entry("backup")!=SIZE_MAX&&
		chooser_entry("notes.txt")==SIZE_MAX&&
		chooser_entry("disk.img")==SIZE_MAX,
		"the chooser lists folders and leaves files out");
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_ACTIVATE,
		chooser_entry("backup"))==0&&!strcmp(manager.chooser.path,"/src/backup")&&
		chooser_entry("inner")!=SIZE_MAX,"a folder row enters that folder");
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_BACK,0)==0&&
		!strcmp(manager.chooser.path,"/src"),"the chooser back returns");
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_CONFIRM,0)==0&&
		!manager.chooser.visible&&mock.copy_count==1&&
		!strcmp(mock.copy_destination,"/src/notes.txt"),
		"confirm copies the selection to the chosen folder");
	(void)gui_file_manager_destroy(&manager);
}

static void test_browse_move_and_cancel(void){
	memset(&mock,0,sizeof(mock));
	file_manager_test_check(gui_file_manager_init(&manager,&chooser_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/src",true)==0,
		"the manager opens the mock source directory again");
	manager.model.entries[manager_entry("notes.txt")].selected=true;
	manager.model.selected_count=1;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_OPEN,1)>0&&
		manager.chooser.move,"the move chooser marks the destination for moving");
	chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_CANCEL,0);
	file_manager_test_check(!manager.chooser.visible&&
		mock.close_count>0&&mock.copy_count==0,
		"cancelling closes the chooser without an operation");
	(void)gui_file_manager_destroy(&manager);
}

static void test_actions(void){
	memset(&mock,0,sizeof(mock));
	file_manager_test_check(gui_file_manager_init(&manager,&chooser_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/src",true)==0,
		"the manager opens the mock source directory for actions");
	manager.model.entries[manager_entry("disk.img")].selected=true;
	manager.model.selected_count=1;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_MOUNT_SELECTED,0)==0&&
		mock.mount_actions==1&&!strcmp(mock.mount_path,"/src/disk.img"),
		"the mount action passes the selected image to the backend");
	manager.model.entries[manager_entry("disk.img")].selected=false;
	manager.model.selected_count=0;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_RAMDISK,0)==0&&
		mock.ramdisk_actions==1&&!mock.ramdisk_path[0],
		"the ramdisk action reaches the backend without passing a user path");
	mock.run_error=EFBIG;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_RAMDISK,0)<0&&
		manager.error.visible&&manager.error.code==EFBIG&&
		!strcmp(manager.error.operation,"ramdisk"),
		"ramdisk policy failures are retained for the file-manager error UI");
	mock.run_error=0;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_MOUNT_SELECTED,0)<0,
		"mounting without a selection is refused");
	(void)gui_file_manager_destroy(&manager);
}

static void test_destroy_closes_chooser(void){
	unsigned closes;
	memset(&mock,0,sizeof(mock));
	file_manager_test_check(gui_file_manager_init(&manager,&chooser_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/src",true)==0,
		"the manager opens the mock source directory before destroy");
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_OPEN,0)>0,
		"the chooser opens before the manager is destroyed");
	closes=mock.close_count;
	(void)gui_file_manager_destroy(&manager);
	file_manager_test_check(mock.close_count==closes+2U,
		"destroy closes the browsing directory and the chooser directory");
}

static void test_large_directory(void){
	size_t at=0;
	for(unsigned batch=0;batch<CHOOSER_LARGE_BATCHES;batch++){
		for(unsigned index=0;index<CHOOSER_LARGE_DIRS_PER_BATCH;index++,at++){
			snprintf(chooser_large_names[at],sizeof(chooser_large_names[at]),
				"folder-%03zu",at);
			chooser_large[at]=(chooser_listing){
				.name=chooser_large_names[at],
				.type=GUI_FILE_MANAGER_ENTRY_DIRECTORY,
			};
		}
		for(unsigned index=0;index<2U;index++,at++)
			chooser_large[at]=(chooser_listing){
				.name="ordinary-file",
				.type=GUI_FILE_MANAGER_ENTRY_FILE,
			};
	}
	memset(&mock,0,sizeof(mock));
	file_manager_test_check(gui_file_manager_init(&manager,&chooser_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/large",true)==0,
		"the manager opens a directory larger than one chooser page");
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_OPEN,0)>0&&
		manager.chooser.visible&&
		manager.chooser.model.count==GUI_FILE_MANAGER_PAGE_CAPACITY,
		"the chooser fills its page across a short final batch");
	(void)gui_file_manager_destroy(&manager);
}

static void test_open_failure_keeps_prompt(void){
	memset(&mock,0,sizeof(mock));
	file_manager_test_check(gui_file_manager_init(&manager,&chooser_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/src",true)==0,
		"the manager opens the mock source directory for a failed chooser");
	manager.model.entries[manager_entry("notes.txt")].selected=true;
	manager.model.selected_count=1;
	file_manager_test_check(gui_file_manager_begin_prompt(
		&manager,GUI_FILE_MANAGER_PROMPT_COPY
	)>0&&manager.prompt.visible,"the copy prompt is open before browsing");
	mock.fail_next_open=true;
	errno=0;
	file_manager_test_check(chooser_action(GUI_FILE_MANAGER_ACTION_CHOOSER_OPEN,0)<0&&
		errno==EACCES&&manager.prompt.visible&&!manager.chooser.visible&&
		manager.error.visible&&manager.error.code==EACCES,
		"a failed chooser keeps the copy prompt and reports the error");
	(void)gui_file_manager_destroy(&manager);
}

void file_manager_chooser_selftest(void){
	test_mountable();
	test_browse_copy();
	test_browse_move_and_cancel();
	test_actions();
	test_destroy_closes_chooser();
	test_large_directory();
	test_open_failure_keeps_prompt();
}
