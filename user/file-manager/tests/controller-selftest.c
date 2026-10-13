/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../file-manager-private.h"
#include<linux/input-event-codes.h>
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
	unsigned remove_count;
	unsigned launch_count;
	int fail_read;
	int fail_remove;
	int rename_error;
	char opened[GUI_FILE_MANAGER_PATH_MAX];
	char source[GUI_FILE_MANAGER_PATH_MAX];
	char destination[GUI_FILE_MANAGER_PATH_MAX];
};

static file_manager_mock mock;
static gui_file_manager manager;
static uint8_t accessibility_pixels[640*400*4];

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

static int mock_rename(void*opaque,const char*source,const char*destination){
	file_manager_mock*state=opaque;
	state->rename_count++;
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

static struct window_event manager_window_event(
	uint32_t type,int64_t x,int64_t y,uint16_t code,int32_t value,
	uint64_t timestamp
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=1,
		.input={
			.timestamp_ms=timestamp,
			.local_x=x,
			.local_y=y,
			.input_type=type==WINDOW_EVENT_KEYBOARD_KEY||
				type==WINDOW_EVENT_POINTER_BUTTON?EV_KEY:
				type==WINDOW_EVENT_POINTER_AXIS?EV_REL:EV_ABS,
			.input_code=code,
			.input_value=value,
		},
	};
}

static int manager_window_key(uint16_t code,int32_t value){
	struct window_event event=manager_window_event(
		WINDOW_EVENT_KEYBOARD_KEY,0,0,code,value,0
	);
	return gui_file_manager_handle_window_event(&manager,&event,640,400);
}

static int manager_window_type(const uint16_t*codes,size_t count){
	for(size_t index=0;index<count;index++)
		if(manager_window_key(codes[index],1)<0)return -1;
	return 0;
}

static int manager_window_pointer(
	uint32_t type,int64_t x,int64_t y,int32_t value,uint64_t timestamp
){
	uint16_t code=type==WINDOW_EVENT_POINTER_AXIS?REL_WHEEL:BTN_LEFT;
	struct window_event event=manager_window_event(
		type,x,y,code,value,timestamp
	);
	return gui_file_manager_handle_window_event(&manager,&event,640,400);
}

static int manager_window_pointer_button(
	int64_t x,int64_t y,uint16_t code,int32_t value,uint64_t timestamp
){
	struct window_event event=manager_window_event(
		WINDOW_EVENT_POINTER_BUTTON,x,y,code,value,timestamp
	);
	return gui_file_manager_handle_window_event(&manager,&event,640,400);
}

static int manager_window_tap(const gui_rect*frame,uint32_t slot,uint64_t timestamp){
	int64_t x=(int64_t)frame->x+frame->width/2;
	int64_t y=(int64_t)frame->y+frame->height/2;
	struct window_event event=manager_window_event(
		WINDOW_EVENT_TOUCH_DOWN,x,y,BTN_TOUCH,1,timestamp
	);
	int down,up;
	event.input.slot=slot;
	down=gui_file_manager_handle_window_event(&manager,&event,640,400);
	if(down<0)return down;
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	up=gui_file_manager_handle_window_event(&manager,&event,640,400);
	return up<0?up:(down>0||up>0);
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
	)==0&&mock.copy_count==3&&mock.remove_count==1,
		"cross-device move falls back to copy followed by removal");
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
		manager.confirmation.count==2&&mock.remove_count==1,
		"delete request captures selection without touching the backend");
	errno=0;
	file_manager_test_check(gui_file_manager_confirm_delete(
		&manager,token+1
	)<0&&errno==EINVAL&&mock.remove_count==1,
		"delete confirmation rejects a stale token");
	file_manager_test_check(gui_file_manager_confirm_delete(
		&manager,token
	)==0&&mock.remove_count==3&&!manager.confirmation.visible,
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

static void test_window_keyboard_input(void){
	static const uint16_t new_name[]={KEY_N,KEY_E,KEY_W};
	static const uint16_t renamed[]={KEY_R,KEY_E,KEY_N,KEY_A,KEY_M,KEY_E,KEY_D};
	static const uint16_t destination[]={
		KEY_SLASH,KEY_D,KEY_E,KEY_S,KEY_T,KEY_I,KEY_N,KEY_A,KEY_T,KEY_I,KEY_O,KEY_N,
	};
	static const uint16_t other[]={KEY_SLASH,KEY_O,KEY_T,KEY_H,KEY_E,KEY_R};
	static const uint16_t missing[]={
		KEY_SLASH,KEY_M,KEY_I,KEY_S,KEY_S,KEY_I,KEY_N,KEY_G,
	};
	struct window_event event;
	unsigned opened,removed;
	setup_operation_entries();
	event=manager_window_event(
		WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_DOWN,1,0
	);
	event.flags=0;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)==0&&!manager.model.selected_count,
		"window events without a routed target are ignored");
	event.flags=WINDOW_EVENT_HAS_TARGET,event.version=WINDOW_ABI_VERSION+1;
	errno=0;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)<0&&errno==EPROTO,"window input rejects a mismatched ABI version");
	file_manager_test_check(manager_window_key(KEY_DOWN,1)>0&&
		manager.model.selection_cursor==manager_entry("folder")&&
		manager_window_key(KEY_DOWN,1)>0&&
		manager.model.selection_cursor==manager_entry("alpha"),
		"keyboard arrows advance the independent selection cursor");
	file_manager_test_check(manager_window_key(KEY_LEFTSHIFT,1)==0&&
		manager_window_key(KEY_DOWN,1)>0&&manager.model.selected_count==2&&
		manager.model.selection_cursor==manager_entry("beta")&&
		manager_window_key(KEY_LEFTSHIFT,0)==0,
		"Shift and arrow keys extend a stable selection range");
	file_manager_test_check(manager_window_key(KEY_UP,1)>0&&
		manager.model.selected_count==1&&
		manager.model.selection_cursor==manager_entry("alpha")&&
		manager_window_key(KEY_ENTER,1)>0&&mock.launch_count==1&&
		!strcmp(mock.source,"/ops/alpha"),
		"Enter activates the keyboard selection through the backend hook");
	file_manager_test_check(manager_window_key(KEY_DELETE,1)>0&&
		manager.confirmation.visible&&manager_window_key(KEY_ESC,1)>0&&
		!manager.confirmation.visible,
		"Delete and Escape enter and cancel modal confirmation");
	removed=mock.remove_count;
	file_manager_test_check(manager_window_key(KEY_DELETE,1)>0&&
		manager.confirmation.visible&&manager_window_key(KEY_ENTER,1)>0&&
		!manager.confirmation.visible&&mock.remove_count==removed+1,
		"Enter accepts the current deletion confirmation token");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_A,1)>0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager.model.selected_count==manager.model.count,
		"Ctrl+A selects every entry in the current directory page");
	opened=mock.open_count;
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_R,1)>0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		mock.open_count==opened+1&&!strcmp(manager.current_path,"/ops"),
		"Ctrl+R refreshes the current directory");
	file_manager_test_check(manager_window_key(KEY_LEFTALT,1)==0&&
		manager_window_key(KEY_UP,1)>0&&!strcmp(manager.current_path,"/")&&
		manager_window_key(KEY_LEFT,1)>0&&!strcmp(manager.current_path,"/ops")&&
		manager_window_key(KEY_RIGHT,1)>0&&!strcmp(manager.current_path,"/")&&
		manager_window_key(KEY_LEFT,1)>0&&!strcmp(manager.current_path,"/ops")&&
		manager_window_key(KEY_LEFTALT,0)==0,
		"Alt+Up and Alt+Left/Right expose parent and history navigation");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_H,1)>0&&manager.model.show_hidden&&
		manager_window_key(KEY_LEFTCTRL,0)==0,
		"Ctrl+H toggles hidden entries through the routed key stream");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_LEFTSHIFT,1)==0&&manager_window_key(KEY_N,1)>0&&
		manager.prompt.visible&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY&&
		manager_window_key(KEY_LEFTSHIFT,0)==0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager_window_type(new_name,sizeof(new_name)/sizeof(new_name[0]))==0&&
		manager_window_key(KEY_ENTER,1)>0&&!manager.prompt.visible&&
		mock.make_count==1&&!strcmp(mock.destination,"/ops/new"),
		"Ctrl+Shift+N collects and submits a new folder name");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(manager_window_key(KEY_F2,1)>0&&
		manager.prompt.visible&&!strcmp(manager.prompt.edit.text,"alpha")&&
		gui_text_edit_has_selection(&manager.prompt.edit)&&
		manager_window_type(renamed,sizeof(renamed)/sizeof(renamed[0]))==0&&
		manager_window_key(KEY_ENTER,1)>0&&mock.rename_count==1&&
		!strcmp(mock.source,"/ops/alpha")&&!strcmp(mock.destination,"/ops/renamed"),
		"F2 replaces the selected entry name through the rename prompt");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_C,1)>0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_COPY&&
		manager_window_type(destination,sizeof(destination)/sizeof(destination[0]))==0&&
		manager_window_key(KEY_ENTER,1)>0&&mock.copy_count==1&&
		!strcmp(mock.destination,"/destination/alpha"),
		"Ctrl+C prompts for and executes a copy destination");
	select_name("beta",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_X,1)>0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_MOVE&&
		manager_window_type(other,sizeof(other)/sizeof(other[0]))==0&&
		manager_window_key(KEY_ENTER,1)>0&&mock.rename_count==2&&
		!strcmp(mock.source,"/ops/beta")&&!strcmp(mock.destination,"/other/beta"),
		"Ctrl+X prompts for and executes a move destination");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(manager_window_key(KEY_F2,1)>0&&
		manager.prompt.visible&&manager_window_key(KEY_ESC,1)>0&&
		!manager.prompt.visible,"Escape cancels a pending file operation prompt");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_L,1)>0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION&&
		!strcmp(manager.prompt.edit.text,"/ops")&&
		gui_text_edit_has_selection(&manager.prompt.edit)&&
		manager_window_type(other,sizeof(other)/sizeof(other[0]))==0&&
		manager_window_key(KEY_ENTER,1)>0&&!manager.prompt.visible&&
		!strcmp(manager.current_path,"/other"),
		"Ctrl+L replaces the current path and opens the submitted location");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_L,1)>0&&manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager_window_type(missing,sizeof(missing)/sizeof(missing[0]))==0&&
		manager_window_key(KEY_ENTER,1)<0&&manager.error.visible&&
		manager.error.code==ENOENT&&!strcmp(manager.current_path,"/other")&&
		manager_window_key(KEY_ESC,1)>0&&!manager.error.visible,
		"a failed location submission keeps the current directory and reports the error");
	gui_file_manager_destroy(&manager);
}

static void test_window_pointer_input(void){
	file_manager_layout layout;
	gui_rect frame={0,0,640,400};
	size_t alpha;
	int64_t row_y;
	unsigned opened;
	setup_operation_entries();
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&layout.list_header_count==FILE_MANAGER_SORT_FIELD_COUNT&&
		manager_window_tap(&layout.list_header_controls[GUI_FILE_MANAGER_SORT_SIZE],1,50)>0&&
		manager.model.sort_field==GUI_FILE_MANAGER_SORT_SIZE&&
		manager.model.sort_direction==GUI_FILE_MANAGER_SORT_ASCENDING&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		manager_window_tap(&layout.list_header_controls[GUI_FILE_MANAGER_SORT_SIZE],1,75)>0&&
		manager.model.sort_direction==GUI_FILE_MANAGER_SORT_DESCENDING,
		"touching a list header selects its sort field and then toggles direction");
	alpha=manager_entry("alpha");
	row_y=FILE_MANAGER_TOOLBAR_HEIGHT+FILE_MANAGER_PATH_HEIGHT+
		FILE_MANAGER_HEADER_HEIGHT+(int64_t)alpha*FILE_MANAGER_ROW_HEIGHT+4;
	file_manager_test_check(manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,20,row_y,1,100
	)>0&&manager.model.selection_cursor==alpha&&manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,20,row_y,0,100
	)==0,"a routed primary-button press selects the hit list row");
	file_manager_test_check(manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,20,row_y,1,300
	)>0&&manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,20,row_y,0,300
	)>0&&mock.launch_count==1,
		"two completed clicks inside 500 ms activate the same entry");
	opened=mock.open_count;
	/* Take the point from the layout so button widths stay free to change. */
	{
		const gui_rect*reload=&layout.toolbar_controls[3];
		int64_t reload_x=reload->x+(int64_t)reload->width/2;
		int64_t reload_y=reload->y+(int64_t)reload->height/2;
		file_manager_test_check(layout.toolbar_count>3&&manager_window_pointer(
			WINDOW_EVENT_POINTER_BUTTON,reload_x,reload_y,1,600
		)==0&&manager_window_pointer(
			WINDOW_EVENT_POINTER_BUTTON,reload_x,reload_y,0,600
		)>0&&mock.open_count==opened+1,
			"toolbar hit testing dispatches refresh on release over the same button");
	}
	file_manager_test_check(manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,200,FILE_MANAGER_TOOLBAR_HEIGHT+8,1,700
	)==0&&manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,200,FILE_MANAGER_TOOLBAR_HEIGHT+8,0,700
	)>0&&manager.prompt.visible&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION&&
		manager_window_key(KEY_ESC,1)>0&&!manager.prompt.visible,
		"clicking the path bar opens and can cancel the location editor");
	file_manager_test_check(manager_action(
		GUI_FILE_MANAGER_ACTION_GRID_VIEW,0,0,NULL,0
	)>0&&gui_scroll_set_extents(
		&manager.model.scroll,640,FILE_MANAGER_TILE_HEIGHT,640,310
	)==0,"grid input fixture establishes matching viewport extents");
	alpha=manager_entry("alpha");
	file_manager_test_check(manager_window_pointer(
		WINDOW_EVENT_POINTER_BUTTON,
		(int64_t)(alpha%5)*FILE_MANAGER_TILE_WIDTH+8,
		FILE_MANAGER_TOOLBAR_HEIGHT+FILE_MANAGER_PATH_HEIGHT+
			(int64_t)(alpha/5)*FILE_MANAGER_TILE_HEIGHT+8,1,900
	)>0&&manager.model.selection_cursor==alpha,
		"grid hit testing maps a pointer press to the expected tile");
	gui_file_manager_destroy(&manager);
}

static void test_window_scroll_and_touch(void){
	struct window_event event;
	uint64_t before;
	size_t selected;
	unsigned launched;
	setup_many_entries();
	file_manager_test_check(gui_file_manager_init(&manager,&mock_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/many",true)==0&&
		gui_scroll_set_extents(
			&manager.model.scroll,640,
			(uint64_t)manager.model.count*FILE_MANAGER_ROW_HEIGHT,640,286
		)==0&&gui_scroll_to(&manager.model.scroll,0,200)==0,
		"scroll input fixture initializes a bounded directory viewport");
	before=manager.model.scroll.offset_y;
	file_manager_test_check(manager_window_pointer(
		WINDOW_EVENT_POINTER_AXIS,20,120,1,0
	)>0&&manager.model.scroll.offset_y<before,
		"positive vertical wheel input scrolls toward the directory start");
	event=manager_window_event(
		WINDOW_EVENT_TOUCH_DOWN,20,
		FILE_MANAGER_TOOLBAR_HEIGHT+FILE_MANAGER_PATH_HEIGHT+
			FILE_MANAGER_HEADER_HEIGHT+4,
		BTN_TOUCH,1,1200
	);
	event.input.slot=3;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&manager.touch_active&&manager.touch_scroll_candidate&&
		manager.model.selection_cursor==SIZE_MAX,
		"touch down defers list selection until the gesture is known to be a tap");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.slot=4,event.input.input_value=0;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)==0&&manager.touch_active,
		"an unrelated touch slot cannot release the active contact");
	event.input.slot=3;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&!manager.touch_active&&manager.model.selection_cursor!=SIZE_MAX,
		"the matching stationary touch selects its list row");
	launched=mock.launch_count;
	event=manager_window_event(
		WINDOW_EVENT_TOUCH_DOWN,20,
		FILE_MANAGER_TOOLBAR_HEIGHT+FILE_MANAGER_PATH_HEIGHT+
			FILE_MANAGER_HEADER_HEIGHT+4,
		BTN_TOUCH,1,1250
	);
	event.input.slot=4;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&manager.touch_active,
		"a second stationary touch begins another tap candidate");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&
		mock.launch_count==launched+1,
		"a second stationary touch retains double-tap entry activation");
	launched=mock.launch_count;
	selected=manager.model.selection_cursor;
	before=manager.model.scroll.offset_y;
	event=manager_window_event(
		WINDOW_EVENT_TOUCH_DOWN,20,330,BTN_TOUCH,1,1300
	);
	event.input.slot=5;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&manager.touch_active&&manager.pointer_down,
		"a content touch starts a pending tap before scrolling");
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.input.input_value=0;
	event.input.local_y-=FILE_MANAGER_ROW_HEIGHT*3U+
		FILE_MANAGER_TOUCH_SCROLL_THRESHOLD;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&manager.touch_scrolling&&!manager.pointer_down&&
		manager.model.scroll.offset_y>before&&
		manager.model.selection_cursor==selected,
		"an upward touch drag scrolls without selecting or activating another entry");
	event.type=WINDOW_EVENT_TOUCH_CANCEL,event.input.slot=6;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)==0&&manager.touch_active,
		"an unrelated touch slot cannot cancel the active scroll gesture");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.slot=5;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&!manager.touch_active&&!manager.touch_scrolling&&
		manager.model.selection_cursor==selected&&mock.launch_count==launched,
		"ending a touch scroll does not activate the row under the release point");
	event=manager_window_event(
		WINDOW_EVENT_TOUCH_DOWN,20,330,BTN_TOUCH,1,1400
	);
	event.input.slot=7;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)>0&&manager.touch_active,"overflow fixture starts a touch candidate");
	event.type=WINDOW_EVENT_TOUCH_MOTION;
	event.flags|=WINDOW_EVENT_OVERFLOW;
	event.input.local_y-=FILE_MANAGER_ROW_HEIGHT;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)==0&&!manager.touch_active&&!manager.touch_scrolling&&!manager.pointer_down,
		"event overflow clears every pending touch-scroll state before dispatch");
	event=manager_window_event(
		WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_LEFTCTRL,1,0
	);
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)==0&&manager.control_pressed,"modifier state is retained between routed events");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
	file_manager_test_check(gui_file_manager_handle_window_event(
		&manager,&event,640,400
	)==0&&!manager.control_pressed&&!manager.pointer_down,
		"focus loss resets transient keyboard and pointer state");
	gui_file_manager_destroy(&manager);
}

static void test_window_action_menu(void){
	file_manager_layout layout;
	gui_rect frame={0,0,640,400};
	gui_rect entry;
	size_t alpha,beta;
	unsigned removed;
	setup_operation_entries();
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&layout.toolbar_count==file_manager_toolbar_control_count()&&
		manager_window_tap(&layout.toolbar_controls[4],1,2000)>0&&
		manager.actions_menu_visible,
		"touching Actions opens the menu defined by the shared layout");
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.action_menu_controls[0],1,2100)>0&&
		manager.prompt.visible&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_CREATE_DIRECTORY&&
		!manager.actions_menu_visible,
		"the Actions menu opens a create-folder prompt by touch");
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.dialog_cancel,1,2200)>0&&
		!manager.prompt.visible,
		"the shared dialog Cancel control dismisses a prompt by touch");
	alpha=manager_entry("alpha");
	entry=file_manager_layout_entry_frame(&manager,&layout,alpha);
	file_manager_test_check(alpha!=SIZE_MAX&&manager_window_pointer_button(
		entry.x+8,entry.y+8,BTN_RIGHT,1,2250
	)==0&&manager_window_pointer_button(
		entry.x+8,entry.y+8,BTN_RIGHT,0,2250
	)>0&&manager.actions_menu_visible&&manager.actions_menu_contextual&&
		manager.model.selection_cursor==alpha&&manager.model.selected_count==1&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		layout.action_menu.x>=frame.x&&layout.action_menu.y>=frame.y&&
		(int64_t)layout.action_menu.x+layout.action_menu.width<=
			(int64_t)frame.x+frame.width&&
		(int64_t)layout.action_menu.y+layout.action_menu.height<=
			(int64_t)frame.y+frame.height&&manager_window_key(KEY_ESC,1)>0&&
		!manager.actions_menu_visible,
		"right-clicking an entry selects it and opens a window-bounded context menu");
	file_manager_action_menu_open(
		&manager,true,INT32_MAX,INT32_MAX,SIZE_MAX
	);
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&(int64_t)layout.action_menu.x+layout.action_menu.width==
		(int64_t)frame.x+frame.width&&
		(int64_t)layout.action_menu.y+layout.action_menu.height==
		(int64_t)frame.y+frame.height,
		"context-menu placement clamps extreme pointer coordinates to the window");
	file_manager_action_menu_close(&manager);
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	select_name("beta",GUI_FILE_MANAGER_SELECT_TOGGLE);
	beta=manager_entry("beta");
	entry=file_manager_layout_entry_frame(&manager,&layout,beta);
	file_manager_test_check(beta!=SIZE_MAX&&manager_window_pointer_button(
		entry.x+8,entry.y+8,BTN_RIGHT,0,2275
	)>0&&manager.model.selected_count==2&&manager.actions_menu_visible&&
		manager_window_key(KEY_ESC,1)>0,
		"right-clicking an existing selection preserves the multi-selection");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(manager_window_key(KEY_MENU,1)>0&&
		manager.actions_menu_visible&&manager.actions_menu_contextual&&
		manager.actions_menu_focus==0&&manager_window_key(KEY_RIGHT,1)>0&&
		manager.actions_menu_focus==4&&manager_window_key(KEY_LEFT,1)>0&&
		manager.actions_menu_focus==0&&manager_window_key(KEY_ESC,1)>0,
		"the Menu key opens and spatially navigates the selected entry's context menu");
	file_manager_test_check(manager_window_key(KEY_LEFTSHIFT,1)==0&&
		manager_window_key(KEY_F10,1)>0&&manager_window_key(KEY_LEFTSHIFT,0)==0&&
		manager_window_key(KEY_DOWN,1)>0&&manager.actions_menu_focus==1&&
		manager_window_key(KEY_ENTER,1)>0&&manager.prompt.visible&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_RENAME&&
		!strcmp(manager.prompt.edit.text,"alpha")&&
		manager_window_key(KEY_ESC,1)>0&&!manager.prompt.visible,
		"Shift+F10 exposes the same keyboard-operable context actions");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.toolbar_controls[4],1,2300)>0&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		manager_window_tap(&layout.action_menu_controls[1],1,2400)>0&&
		manager.prompt.visible&&manager.prompt.action==GUI_FILE_MANAGER_PROMPT_RENAME&&
		!strcmp(manager.prompt.edit.text,"alpha"),
		"the Actions menu carries the selected entry into the rename prompt");
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.dialog_cancel,1,2500)>0&&
		!manager.prompt.visible,"touch Cancel also dismisses a prefilled prompt");
	select_name("alpha",GUI_FILE_MANAGER_SELECT_REPLACE);
	removed=mock.remove_count;
	file_manager_test_check(alpha!=SIZE_MAX&&file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.toolbar_controls[4],1,2600)>0&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		manager_window_tap(&layout.action_menu_controls[4],1,2700)>0&&
		manager.confirmation.visible,
		"the Actions menu exposes deletion without a keyboard");
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.dialog_accept,1,2800)>0&&
		!manager.confirmation.visible&&mock.remove_count==removed+1,
		"the shared dialog primary control confirms deletion by touch");
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.toolbar_controls[4],1,2900)>0&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		manager_window_tap(&layout.action_menu_controls[6],1,3000)>0&&
		manager.model.view_mode==GUI_FILE_MANAGER_VIEW_GRID,
		"the Actions menu switches to grid view by touch");
	file_manager_test_check(file_manager_layout_build(
		&manager,&frame,&layout
	)==0&&manager_window_tap(&layout.toolbar_controls[4],1,3100)>0&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		manager_window_tap(&layout.action_menu_controls[7],1,3200)>0&&
		manager.model.show_hidden,
		"the Actions menu toggles hidden files by touch");
	gui_file_manager_destroy(&manager);
}

static void test_window_pagination(void){
	file_manager_accessibility accessibility;
	file_manager_layout layout;
	gui_canvas canvas;
	gui_rect frame={0,0,640,400};
	struct window_event event;
	setup_many_entries();
	file_manager_test_check(gui_file_manager_init(&manager,&mock_ops,&mock)==0&&
		gui_file_manager_open_directory(&manager,"/many",true)==0&&
		file_manager_layout_build(&manager,&frame,&layout)==0&&
		layout.page_control_count==file_manager_page_control_count(),
		"pagination fixture exposes both status-bar page controls");
	file_manager_test_check(manager_window_tap(
		&layout.page_controls[1],9,4000
	)>0&&manager.model.page_start==GUI_FILE_MANAGER_PAGE_CAPACITY&&
		manager.model.source_done,
		"the status-bar next-page control reaches directory entries after the first page");
	file_manager_test_check(manager_window_tap(
		&layout.page_controls[0],10,4100
	)>0&&!manager.model.page_start&&!manager.model.source_done,
		"the status-bar previous-page control returns to the preceding directory page");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_PAGEDOWN,1)>0&&
		manager_window_key(KEY_LEFTCTRL,0)==0&&
		manager.model.page_start==GUI_FILE_MANAGER_PAGE_CAPACITY,
		"Ctrl+PageDown exposes next-page navigation without a pointer");
	file_manager_test_check(manager_window_key(KEY_LEFTCTRL,1)==0&&
		manager_window_key(KEY_PAGEUP,1)>0&&
		manager_window_key(KEY_LEFTCTRL,0)==0&&!manager.model.page_start,
		"Ctrl+PageUp exposes previous-page navigation without a pointer");
	file_manager_test_check(file_manager_accessibility_init(&accessibility)==0&&
		gui_canvas_init(
			&canvas,accessibility_pixels,sizeof(accessibility_pixels),640,400,
			640*4,GUI_PIXEL_ARGB8888
		)==0&&file_manager_accessibility_build(
			&accessibility,&manager,&canvas
		)==0&&gui_accessibility_find(
			&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_PAGE_BASE
		)!=NULL&&gui_accessibility_find(
			&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_PAGE_BASE+1
		)!=NULL,"accessibility publishes both directory page controls");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=FILE_MANAGER_ACCESSIBILITY_PAGE_BASE+1,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	file_manager_test_check(file_manager_accessibility_handle_event(
		&accessibility,&manager,&event
	)==1&&manager.model.page_start==GUI_FILE_MANAGER_PAGE_CAPACITY,
		"accessibility activation reaches the next directory page");
	file_manager_accessibility_destroy(&accessibility);
	gui_file_manager_destroy(&manager);
}

static void test_accessibility(void){
	file_manager_accessibility accessibility;
	gui_canvas canvas;
	struct window_event event;
	size_t alpha;
	setup_operation_entries();
	file_manager_test_check(
		file_manager_accessibility_init(&accessibility)==0&&
		gui_canvas_init(
			&canvas,accessibility_pixels,sizeof(accessibility_pixels),640,400,
			640*4,GUI_PIXEL_ARGB8888
		)==0&&file_manager_accessibility_build(
			&accessibility,&manager,&canvas
		)==0&&gui_accessibility_find(
			&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_CONTENT_ID
		)!=NULL&&gui_accessibility_find(
			&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_PATH_CONTROL_ID
		)!=NULL&&gui_accessibility_find(
			&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_HEADER_BASE
		)!=NULL,
		"file manager publishes bounded directory semantics");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=FILE_MANAGER_ACCESSIBILITY_PATH_CONTROL_ID,
			.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,
		},
	};
	file_manager_test_check(file_manager_accessibility_handle_event(
		&accessibility,&manager,&event
	)==1&&manager.prompt.visible&&
		manager.prompt.action==GUI_FILE_MANAGER_PROMPT_OPEN_LOCATION&&
		accessibility.focused_id==FILE_MANAGER_ACCESSIBILITY_DIALOG_FIELD_ID,
		"accessibility activation opens and focuses the location editor");
	gui_file_manager_cancel_prompt(&manager);
	event.accessibility.node_id=FILE_MANAGER_ACCESSIBILITY_HEADER_BASE+
		GUI_FILE_MANAGER_SORT_TYPE;
	file_manager_test_check(file_manager_accessibility_handle_event(
		&accessibility,&manager,&event
	)==1&&manager.model.sort_field==GUI_FILE_MANAGER_SORT_TYPE&&
		manager.model.sort_direction==GUI_FILE_MANAGER_SORT_ASCENDING&&
		accessibility.focused_id==event.accessibility.node_id,
		"accessibility activation selects a list sort field");
	alpha=manager_entry("alpha");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE+alpha,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	file_manager_test_check(
		alpha!=SIZE_MAX&&file_manager_accessibility_handle_event(
			&accessibility,&manager,&event
		)==1&&accessibility.focused_id==
			FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE+alpha,
		"file manager focuses a directory entry through accessibility");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE;
	file_manager_test_check(
		file_manager_accessibility_handle_event(
			&accessibility,&manager,&event
		)==1&&mock.launch_count==1,
		"file manager activates an entry through accessibility");
	event.accessibility.node_id=FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE+4;
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE;
	file_manager_test_check(file_manager_accessibility_handle_event(
		&accessibility,&manager,&event
	)==1&&manager.actions_menu_visible&&file_manager_accessibility_build(
		&accessibility,&manager,&canvas
	)==0&&gui_accessibility_find(
		&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE
	)!=NULL,"accessibility exposes the opened Actions menu");
	event.accessibility.node_id=FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE;
	file_manager_test_check(file_manager_accessibility_handle_event(
		&accessibility,&manager,&event
	)==1&&manager.prompt.visible&&file_manager_accessibility_build(
		&accessibility,&manager,&canvas
	)==0&&gui_accessibility_find(
		&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_DIALOG_FIELD_ID
	)!=NULL&&gui_accessibility_find(
		&accessibility.tree,FILE_MANAGER_ACCESSIBILITY_DIALOG_ACCEPT_ID
	)!=NULL,"accessibility publishes prompt editing and confirmation controls");
	event.accessibility.node_id=FILE_MANAGER_ACCESSIBILITY_DIALOG_CANCEL_ID;
	file_manager_test_check(file_manager_accessibility_handle_event(
		&accessibility,&manager,&event
	)==1&&!manager.prompt.visible,
		"accessibility can cancel a file-operation prompt");
	file_manager_accessibility_destroy(&accessibility);
	gui_file_manager_destroy(&manager);
}

void file_manager_controller_selftest(void){
	test_paging_and_navigation();
	test_file_operations();
	test_dispatch_and_errors();
	test_window_keyboard_input();
	test_window_pointer_input();
	test_window_scroll_and_touch();
	test_window_action_menu();
	test_window_pagination();
	test_accessibility();
}
