/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../file-manager-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct file_manager_mock file_manager_mock;
typedef struct file_manager_mock_handle file_manager_mock_handle;

struct file_manager_mock_handle{
	size_t index;
};

struct file_manager_mock{
	gui_file_manager_entry entries[300];
	size_t entry_count;
	unsigned open_count;
	unsigned close_count;
	unsigned make_count;
	unsigned rename_count;
	unsigned copy_count;
	unsigned move_count;
	unsigned remove_count;
	unsigned launch_count;
	int fail_read;
	int fail_remove;
	int fail_move;
	int rename_error;
	const char*rename_left;
	char opened[GUI_FILE_MANAGER_PATH_MAX];
	char source[GUI_FILE_MANAGER_PATH_MAX];
	char destination[GUI_FILE_MANAGER_PATH_MAX];
};

static file_manager_mock mock;
static gui_file_manager manager;

static int mock_directory_open(void*opaque,const char*path,void**handle){
	file_manager_mock*state=opaque;
	file_manager_mock_handle*directory;
	if(!strcmp(path,"/missing")){errno=ENOENT;return -1;}
	if(!(directory=calloc(1,sizeof(*directory))))return -1;
	state->open_count++;
	strlcpy(state->opened,path,sizeof(state->opened));
	*handle=directory;
	return 0;
}

static int mock_directory_read(
	void*opaque,void*handle,gui_file_manager_entry*entries,
	size_t capacity,size_t*count,bool*done
){
	file_manager_mock*state=opaque;
	file_manager_mock_handle*directory=handle;
	size_t available;
	if(state->fail_read){errno=state->fail_read;state->fail_read=0;return -1;}
	available=state->entry_count-directory->index;
	if(available>capacity)available=capacity;
	memcpy(entries,state->entries+directory->index,available*sizeof(*entries));
	directory->index+=available;
	*count=available,*done=directory->index==state->entry_count;
	return 0;
}

static int mock_directory_close(void*opaque,void*handle){
	file_manager_mock*state=opaque;
	state->close_count++;
	free(handle);
	return 0;
}

static int mock_make_directory(void*opaque,const char*path){
	file_manager_mock*state=opaque;
	state->make_count++;
	strlcpy(state->destination,path,sizeof(state->destination));
	return 0;
}

static int mock_rename(void*opaque,const char*source,const char*destination,char*left){
	file_manager_mock*state=opaque;
	state->rename_count++;
	if(state->rename_left){
		strlcpy(left,state->rename_left,GUI_FILE_MANAGER_PATH_MAX);
		state->rename_left=NULL;
	}
	strlcpy(state->source,source,sizeof(state->source));
	strlcpy(state->destination,destination,sizeof(state->destination));
	if(state->rename_error){errno=state->rename_error;state->rename_error=0;return -1;}
	return 0;
}

static int mock_copy(
	void*opaque,const char*source,const char*destination,
	gui_file_manager_entry_type type
){
	file_manager_mock*state=opaque;
	(void)type;
	state->copy_count++;
	strlcpy(state->source,source,sizeof(state->source));
	strlcpy(state->destination,destination,sizeof(state->destination));
	return 0;
}

static int mock_move(
	void*opaque,const char*source,const char*destination,
	gui_file_manager_entry_type type
){
	file_manager_mock*state=opaque;
	(void)type;
	state->move_count++;
	strlcpy(state->source,source,sizeof(state->source));
	strlcpy(state->destination,destination,sizeof(state->destination));
	if(state->fail_move){errno=state->fail_move;state->fail_move=0;return -1;}
	return 0;
}

static int mock_remove(
	void*opaque,const char*path,gui_file_manager_entry_type type
){
	file_manager_mock*state=opaque;
	(void)type;
	state->remove_count++;
	strlcpy(state->source,path,sizeof(state->source));
	if(state->fail_remove){errno=state->fail_remove;state->fail_remove=0;return -1;}
	return 0;
}

static int mock_launch(
	void*opaque,const char*path,gui_file_manager_entry_type type
){
	file_manager_mock*state=opaque;
	(void)type;
	state->launch_count++;
	strlcpy(state->source,path,sizeof(state->source));
	return 0;
}

static const gui_file_manager_backend_ops mock_ops={
	.directory_open=mock_directory_open,
	.directory_read=mock_directory_read,
	.directory_close=mock_directory_close,
	.make_directory=mock_make_directory,
	.rename_path=mock_rename,
	.copy_path=mock_copy,
	.move_path=mock_move,
	.remove_path=mock_remove,
	.open_path=mock_launch,
};

static void mock_entry(
	gui_file_manager_entry*entry,const char*name,
	gui_file_manager_entry_type type,uint64_t order
){
	*entry=(gui_file_manager_entry){
		.type=type,
		.size=order,
		.modified=(int64_t)order,
		.order=order,
	};
	strlcpy(entry->name,name,sizeof(entry->name));
}

static size_t manager_entry(const char*name){
	for(size_t index=0;index<manager.model.count;index++)
		if(!strcmp(manager.model.entries[index].name,name))return index;
	return SIZE_MAX;
}

static int manager_action(
	gui_file_manager_action action,size_t index,
	gui_file_manager_selection_mode selection,const char*text,uint64_t token
){
	gui_file_manager_event event={
		.action=action,
		.index=index,
		.selection_mode=selection,
		.token=token,
		.text=text,
	};
	return gui_file_manager_dispatch(&manager,&event);
}

static void setup_many_entries(void){
	memset(&mock,0,sizeof(mock));
	mock.entry_count=300;
	mock_entry(&mock.entries[0],".secret",GUI_FILE_MANAGER_ENTRY_FILE,0);
	for(size_t index=1;index<mock.entry_count;index++){
		char name[32];
		snprintf(name,sizeof(name),"file-%03zu",index);
		mock_entry(&mock.entries[index],name,GUI_FILE_MANAGER_ENTRY_FILE,index);
	}
}

static void test_paging_and_navigation(void){
	gui_file_manager_event event={.action=GUI_FILE_MANAGER_ACTION_TOGGLE_HIDDEN};
	setup_many_entries();
	file_manager_test_check(gui_file_manager_init(&manager,&mock_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/many",true)==0&&
		manager.model.count==GUI_FILE_MANAGER_PAGE_CAPACITY&&
		!manager.model.source_done,"controller fills one bounded directory page");
	file_manager_test_check(gui_file_manager_next_page(&manager)>0&&
		manager.model.page_start==GUI_FILE_MANAGER_PAGE_CAPACITY&&
		manager.model.count==43&&manager.model.source_done,
		"next page consumes the remaining visible entries");
	file_manager_test_check(gui_file_manager_previous_page(&manager)>0&&
		!manager.model.page_start&&
		manager.model.count==GUI_FILE_MANAGER_PAGE_CAPACITY,
		"previous page reopens and seeks by visible entry count");
	file_manager_test_check(gui_file_manager_dispatch(&manager,&event)>=0&&
		manager.model.show_hidden&&manager.model.count==GUI_FILE_MANAGER_PAGE_CAPACITY&&
		manager_entry(".secret")!=SIZE_MAX,
		"hidden-file toggle reloads from the first page");
	file_manager_test_check(gui_file_manager_open_directory(
		&manager,"/other",true
	)==0&&manager_action(GUI_FILE_MANAGER_ACTION_BACK,0,0,NULL,0)>0&&
		!strcmp(manager.current_path,"/many")&&
		manager_action(GUI_FILE_MANAGER_ACTION_FORWARD,0,0,NULL,0)>0&&
		!strcmp(manager.current_path,"/other"),
		"controller connects back and forward actions to navigation history");
	file_manager_test_check(manager_action(
		GUI_FILE_MANAGER_ACTION_UP,0,0,NULL,0
	)>=0&&!strcmp(manager.current_path,"/"),
		"up action navigates to the normalized parent");
	gui_file_manager_destroy(&manager);
	file_manager_test_check(!manager.history.paths&&!manager.history.count&&
		!manager.history.capacity,"controller destruction releases navigation history");
}

static void setup_operation_entries(void){
	memset(&mock,0,sizeof(mock));
	mock.entry_count=3;
	mock_entry(&mock.entries[0],"alpha",GUI_FILE_MANAGER_ENTRY_FILE,0);
	mock_entry(&mock.entries[1],"beta",GUI_FILE_MANAGER_ENTRY_FILE,1);
	mock_entry(&mock.entries[2],"folder",GUI_FILE_MANAGER_ENTRY_DIRECTORY,2);
	gui_file_manager_init(&manager,&mock_ops,&mock);
	gui_file_manager_open_directory(&manager,"/ops",true);
}

static void select_name(const char*name,gui_file_manager_selection_mode mode){
	size_t index=manager_entry(name);
	file_manager_test_check(index!=SIZE_MAX&&manager_action(
		GUI_FILE_MANAGER_ACTION_SELECT,index,mode,NULL,0
	)>0,"controller selects a named mock entry");
}

static void test_file_operations(void){
	uint64_t token;
	setup_operation_entries();
	file_manager_test_check(gui_file_manager_create_directory(&manager,"new")==0&&
		mock.make_count==1&&!strcmp(mock.destination,"/ops/new"),
		"create-directory action builds a bounded child path");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(gui_file_manager_rename_selection(
		&manager,"renamed"
	)==0&&mock.rename_count==1&&!strcmp(mock.source,"/ops/alpha")&&
		!strcmp(mock.destination,"/ops/renamed"),
		"rename action requires one selection and a leaf name");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	select_name("beta",GUI_FILE_MANAGER_SELECT_TOGGLE);
	file_manager_test_check(gui_file_manager_copy_selection(
		&manager,"/destination"
	)==0&&mock.copy_count==2&&!strcmp(mock.destination,"/destination/beta"),
		"copy action applies to every selected entry");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	mock.rename_error=EXDEV;
	file_manager_test_check(gui_file_manager_move_selection(
		&manager,"/other-device"
	)==0&&mock.move_count==1&&mock.copy_count==2&&!mock.remove_count&&
		!strcmp(mock.source,"/ops/alpha")&&!strcmp(mock.destination,"/other-device/alpha"),
		"cross-device move leaves copying and removal to the backend");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	mock.rename_error=EXDEV,mock.fail_move=ENOTEMPTY;
	file_manager_test_check(gui_file_manager_move_selection(
		&manager,"/other-device"
	)<0&&manager.error.visible&&manager.error.code==ENOTEMPTY&&
		!strcmp(manager.error.operation,"move")&&!strcmp(manager.error.path,"/ops/alpha"),
		"a cross-device move that keeps part of the source reports it");
	gui_file_manager_clear_error(&manager);
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	mock.rename_error=EIO,mock.rename_left="/ops/.aside";
	file_manager_test_check(gui_file_manager_rename_selection(
		&manager,"ALPHA"
	)<0&&manager.error.visible&&manager.error.code==EIO&&
		!strcmp(manager.error.operation,"rename left the file at")&&
		!strcmp(manager.error.path,"/ops/.aside"),
		"a rename that cannot be undone reports where the file is");
	gui_file_manager_clear_error(&manager);
	mock.rename_error=EIO;
	file_manager_test_check(gui_file_manager_rename_selection(
		&manager,"ALPHA"
	)<0&&!strcmp(manager.error.operation,"rename")&&
		!strcmp(manager.error.path,"/ops/alpha"),
		"a rename that changed nothing reports the source");
	gui_file_manager_clear_error(&manager);
	select_name("folder",GUI_FILE_MANAGER_SELECT_REPLACE);
	errno=0;
	file_manager_test_check(gui_file_manager_copy_selection(
		&manager,"/ops/folder/subdirectory"
	)<0&&errno==EINVAL,"copy rejects a directory destination inside its source");
	gui_file_manager_clear_error(&manager);
	select_name("folder",GUI_FILE_MANAGER_SELECT_REPLACE);
	select_name("alpha",GUI_FILE_MANAGER_SELECT_TOGGLE);
	file_manager_test_check(gui_file_manager_request_delete(&manager)>0,
		"delete request enters confirmation state");
	token=manager.confirmation.token;
	file_manager_test_check(token&&manager.confirmation.visible&&
		manager.confirmation.count==2&&!mock.remove_count,
		"delete request captures selection without touching the backend");
	errno=0;
	file_manager_test_check(gui_file_manager_confirm_delete(
		&manager,token+1
	)<0&&errno==EINVAL&&!mock.remove_count,
		"delete confirmation rejects a stale token");
	file_manager_test_check(gui_file_manager_confirm_delete(
		&manager,token
	)==0&&mock.remove_count==2&&!manager.confirmation.visible,
		"matching delete confirmation removes the captured selection");
	gui_file_manager_destroy(&manager);
}

static void test_dispatch_and_errors(void){
	uint64_t token;
	setup_operation_entries();
	file_manager_test_check(manager_action(
		GUI_FILE_MANAGER_ACTION_GRID_VIEW,0,0,NULL,0
	)>0&&manager.model.view_mode==GUI_FILE_MANAGER_VIEW_GRID&&
		manager_action(GUI_FILE_MANAGER_ACTION_LIST_VIEW,0,0,NULL,0)>0&&
		manager.model.view_mode==GUI_FILE_MANAGER_VIEW_LIST,
		"dispatch switches between list and grid view modes");
	file_manager_test_check(manager_action(
		GUI_FILE_MANAGER_ACTION_ACTIVATE,manager_entry("folder"),0,NULL,0
	)==0&&!strcmp(manager.current_path,"/ops/folder"),
		"activating a directory navigates into it");
	gui_file_manager_open_directory(&manager,"/ops",false);
	file_manager_test_check(manager_action(
		GUI_FILE_MANAGER_ACTION_ACTIVATE,manager_entry("alpha"),0,NULL,0
	)==0&&mock.launch_count==1&&!strcmp(mock.source,"/ops/alpha"),
		"activating a file delegates to the backend association hook");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(gui_file_manager_request_delete(&manager)>0,
		"error-path delete request enters confirmation state");
	token=manager.confirmation.token;
	mock.fail_remove=EACCES;
	file_manager_test_check(gui_file_manager_confirm_delete(
		&manager,token
	)<0&&manager.error.visible&&manager.error.code==EACCES&&
		!strcmp(manager.error.operation,"delete"),
		"backend failures become explicit bounded error-dialog state");
	file_manager_test_check(manager_action(
		GUI_FILE_MANAGER_ACTION_CANCEL,0,0,NULL,0
	)>0&&!manager.error.visible&&!manager.confirmation.visible,
		"cancel dismisses confirmation and error state");
	gui_file_manager_destroy(&manager);
	setup_operation_entries();
	mock.fail_read=EIO;
	file_manager_test_check(gui_file_manager_reload(&manager)<0&&
		manager.error.visible&&manager.error.code==EIO,
		"directory read failures are retained for rendering");
	gui_file_manager_destroy(&manager);
}

/* A prompt as the window drives it: begin, the field's text, submit. */
static int prompt_submit(gui_file_manager_prompt_action action,const char*text){
	if(gui_file_manager_begin_prompt(&manager,action)<=0)return -1;
	if(gui_text_edit_set_text(&manager.prompt.edit,text,strlen(text))<0)return -1;
	return gui_file_manager_submit_prompt(&manager);
}

static void test_prompts(void){
	setup_operation_entries();
	file_manager_test_check(prompt_submit(GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY,"new")>=0&&
		mock.make_count==1&&!strcmp(mock.destination,"/ops/new")&&!manager.prompt.visible,
		"the new-folder prompt creates its directory and closes");
	file_manager_test_check(gui_file_manager_begin_prompt(&manager,GUI_FILE_MANAGER_PROMPT_RENAME)==0&&
		!manager.prompt.visible,"renaming asks for a name only with one entry selected");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(gui_file_manager_begin_prompt(&manager,GUI_FILE_MANAGER_PROMPT_RENAME)>0&&
		!strcmp(manager.prompt.edit.text,"alpha"),"the rename prompt starts from the entry's name");
	gui_file_manager_cancel_prompt(&manager);
	file_manager_test_check(prompt_submit(GUI_FILE_MANAGER_PROMPT_RENAME,"renamed")>=0&&
		mock.rename_count==1&&!strcmp(mock.destination,"/ops/renamed"),
		"the rename prompt renames the selected entry");
	file_manager_test_check(prompt_submit(GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION,"/missing")<0&&
		manager.error.visible&&manager.error.code==ENOENT&&!strcmp(manager.error.path,"/missing")&&
		!strcmp(manager.current_path,"/ops"),
		"a location that cannot open leaves the directory and reports why");
	gui_file_manager_clear_error(&manager);
	file_manager_test_check(prompt_submit(GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION,"/elsewhere")>=0&&
		!strcmp(manager.current_path,"/elsewhere"),"an open-location prompt navigates");
	gui_file_manager_destroy(&manager);
}

void file_manager_controller_selftest(void){
	test_paging_and_navigation();
	test_file_operations();
	test_dispatch_and_errors();
	test_prompts();
}
