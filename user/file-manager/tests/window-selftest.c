/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../file-manager-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

/* Long enough for a changed accessibility tree to come due. */
#define WINDOW_TEST_SETTLE_MS 300

typedef struct window_mock_handle{
	const char*path;
	size_t index;
}window_mock_handle;

static window_fake window_mock;
static unsigned window_made;
static unsigned window_mount_actions;
static unsigned window_ramdisk_actions;
static size_t window_listing_count;
static char window_made_path[GUI_FILE_MANAGER_PATH_MAX];
static char window_action_path[GUI_FILE_MANAGER_PATH_MAX];

/* /root holds a folder and two files, more on request; every other directory is empty. */
static int window_open(void*opaque,const char*path,void**handle){
	window_mock_handle*directory=calloc(1,sizeof(*directory));
	(void)opaque;
	if(!directory)return -1;
	directory->path=strcmp(path,"/root")?"":"/root";
	*handle=directory;
	return 0;
}

static int window_read(
	void*opaque,void*handle,gui_file_manager_entry*entries,size_t capacity,size_t*count,bool*done
){
	static const struct{const char*name;gui_file_manager_entry_type type;}listing[]={
		{"docs",GUI_FILE_MANAGER_ENTRY_DIRECTORY},{"notes.txt",GUI_FILE_MANAGER_ENTRY_FILE},
		{"disk.img",GUI_FILE_MANAGER_ENTRY_FILE},
	};
	window_mock_handle*directory=handle;
	size_t named=sizeof(listing)/sizeof(listing[0]);
	size_t total=directory->path[0]?window_listing_count:0;
	(void)opaque;
	*count=0;
	while(directory->index<total&&*count<capacity){
		gui_file_manager_entry*entry=&entries[(*count)++];
		bool fill=directory->index>=named;
		*entry=(gui_file_manager_entry){
			.type=fill?GUI_FILE_MANAGER_ENTRY_FILE:listing[directory->index].type,
			.size=12,.order=directory->index,
		};
		if(fill)snprintf(entry->name,sizeof(entry->name),"tile-%02zu.txt",directory->index);
		else strlcpy(entry->name,listing[directory->index].name,sizeof(entry->name));
		directory->index++;
	}
	*done=directory->index==total;
	return 0;
}

static int window_close(void*opaque,void*handle){
	(void)opaque;
	free(handle);
	return 0;
}

static int window_make(void*opaque,const char*path){
	(void)opaque;
	window_made++;
	strlcpy(window_made_path,path,sizeof(window_made_path));
	return 0;
}

static int window_refuse(void*opaque,const char*source,const char*destination,char*left){
	(void)opaque,(void)source,(void)destination,(void)left;
	errno=EROFS;
	return -1;
}

static int window_refuse_copy(void*opaque,const char*source,const char*destination,gui_file_manager_entry_type type){
	(void)opaque,(void)source,(void)destination,(void)type;
	errno=EROFS;
	return -1;
}

static int window_refuse_remove(void*opaque,const char*path,gui_file_manager_entry_type type){
	(void)opaque,(void)path,(void)type;
	errno=EROFS;
	return -1;
}

static int window_run_action(
	void*opaque,const char*path,gui_file_manager_backend_action action
){
	(void)opaque;
	if(action==GUI_FILE_MANAGER_BACKEND_MOUNT){
		window_mount_actions++;
		strlcpy(window_action_path,path,sizeof(window_action_path));
	}else window_ramdisk_actions++;
	return 0;
}

static const gui_file_manager_backend_ops window_ops={
	.directory_open=window_open,
	.directory_read=window_read,
	.directory_close=window_close,
	.make_directory=window_make,
	.rename_path=window_refuse,
	.copy_path=window_refuse_copy,
	.move_path=window_refuse_copy,
	.remove_path=window_refuse_remove,
	.run_action=window_run_action,
};

static bool window_press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0;
}

static bool window_wait_button(aux_lv_window*window,const char*name){
	for(unsigned i=0;i<20;i++){
		if(window_fake_accessibility_find(&window_mock,name,
			WINDOW_ACCESSIBILITY_ROLE_BUTTON))return true;
		aux_lv_tick(20);
		aux_lv_timer_handler();
		if(aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)<0)return false;
	}
	return false;
}

static bool window_activate(
	aux_lv_window*window,const struct window_accessibility_node*node
){
	if(!node)return false;
	window_fake_accessibility_action(
		&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
	);
	return aux_lv_window_dispatch_input(window)==0&&
		aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0;
}

/* The row whose name starts with the entry's: a row reads its name, size and date. */
static const struct window_accessibility_node*window_row(const char*name){
	size_t length=strlen(name);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		if(node->role!=WINDOW_ACCESSIBILITY_ROLE_BUTTON||node->name_length<length)continue;
		if(!memcmp(window_mock.accessibility_text+node->name_offset,name,length)&&
			(node->name_length==length||
			window_mock.accessibility_text[node->name_offset+length]==' '))return node;
	}
	return NULL;
}

static size_t window_model_index(const gui_file_manager*manager,const char*name){
	if(!manager||!name)return SIZE_MAX;
	for(size_t index=0;index<manager->model.count;index++)
		if(!strcmp(manager->model.entries[index].name,name))return index;
	return SIZE_MAX;
}

static bool window_click_row(
	aux_lv_window*window,const struct window_accessibility_node*node
){
	struct window_event events[2];
	int64_t x,y;
	if(!node||!node->width||!node->height)return false;
	x=node->x+(int64_t)(node->width/2U);
	y=node->y+(int64_t)(node->height/2U);
	events[0]=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=x,.local_y=y,.input_code=BTN_LEFT,.input_value=1},
	};
	events[1]=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=x,.local_y=y,.input_code=BTN_LEFT,.input_value=0},
	};
	window_fake_events(&window_mock,events,1);
	if(aux_lv_window_dispatch_input(window)<0)return false;
	window_fake_events(&window_mock,events+1,1);
	return aux_lv_window_dispatch_input(window)==0&&
		aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0;
}

static void window_type(aux_lv_window*window,uint16_t code){
	struct window_event events[2]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=code,.input_value=0}},
	};
	window_fake_events(&window_mock,events,2);
	(void)aux_lv_window_dispatch_input(window);
	(void)aux_lv_window_poll(window,0);
}

static void window_key(aux_lv_window*window,uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	(void)files_event(&event,NULL);
	event.input.input_value=0;
	(void)files_event(&event,NULL);
	files_sync_now();
	(void)aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS);
}

/* The LVGL window over a mock directory: named bar buttons, opening a folder, back, and a new folder. */
void file_manager_window_selftest(void){
	static const char*const buttons[]={
		"Back","Forward","Up","New folder","Open location","Hidden files","Grid or list","Refresh",
	};
	struct aux_lv_window_create options={
		.width=800,
		.height=600,
		.title="Files",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	const struct window_accessibility_node*row;
	gui_file_manager*manager;
	aux_lv_window*window;
	lv_obj_t*screen;
	size_t notes_index,grid_index;
	bool named=true;
	window_made=0;
	window_mount_actions=0;
	window_ramdisk_actions=0;
	window_listing_count=3;
	window_fake_init(&window_mock,800,600);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	file_manager_test_check(files_ui_init(&window_ops,NULL,0,"/root")==0&&(manager=files_model())&&
		manager->model.count==3,"the files window opens a directory over the mock backend");
	file_manager_test_check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	file_manager_test_check(window!=NULL,"open a files window");
	if(!window){
		files_ui_destroy();
		window_fake_fini(&window_mock);
		return;
	}
	manager=files_model();
	notes_index=window_model_index(manager,"notes.txt");
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	files_build(screen,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	file_manager_test_check(aux_lv_window_present(window)==0&&window_mock.accessibility_sets==1&&
		window_row("docs")&&window_row("notes.txt"),"the first frame publishes a row for each entry");
	row=window_row("notes.txt");
	file_manager_test_check(notes_index>0&&notes_index<manager->model.count&&
		window_click_row(window,row)&&manager->model.selected_count==1&&
		manager->model.entries[notes_index].selected,
		"a pointer click selects a non-first row in the small list");
	file_manager_test_check(window_press(window,"Grid or list"),
		"the files window switches to its grid view");
	grid_index=manager->model.count;
	for(size_t index=1;index<manager->model.count;index++)
		if(index!=notes_index){grid_index=index;break;}
	row=grid_index<manager->model.count?
		window_row(manager->model.entries[grid_index].name):NULL;
	file_manager_test_check(grid_index<manager->model.count&&
		notes_index<manager->model.count&&
		window_click_row(window,row)&&manager->model.selected_count==1&&
		manager->model.entries[grid_index].selected&&
		!manager->model.entries[notes_index].selected,
		"a pointer click selects a non-first row in the grid");
	file_manager_test_check(window_press(window,"Grid or list"),
		"the files window returns to its small list");
	for(size_t index=0;index<sizeof(buttons)/sizeof(buttons[0]);index++)
		if(!window_fake_accessibility_find(&window_mock,buttons[index],WINDOW_ACCESSIBILITY_ROLE_BUTTON))named=false;
	file_manager_test_check(named,"each bar button is read by what it does");
	/* Two clicks within the double-click time open what one selects. */
	if((row=window_row("docs"))){
		uint64_t id=row->id;
		window_fake_accessibility_action(&window_mock,id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		(void)aux_lv_window_dispatch_input(window);
		window_fake_accessibility_action(&window_mock,id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		(void)aux_lv_window_dispatch_input(window);
	}
	file_manager_test_check(row&&!strcmp(manager->current_path,"/root/docs"),"a double click on a folder opens it");
	file_manager_test_check(aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0&&window_press(window,"Back")&&
		!strcmp(manager->current_path,"/root"),"the back button returns");
	file_manager_test_check(window_press(window,"New folder")&&manager->prompt.visible&&
		window_wait_button(window,"Cancel"),
		"the new-folder button asks for a name");
	window_type(window,KEY_X);
	window_type(window,KEY_ENTER);
	file_manager_test_check(aux_lv_window_poll(window,WINDOW_TEST_SETTLE_MS)==0&&
		window_made==1&&!strcmp(window_made_path,"/root/x")&&!manager->prompt.visible,
		"the typed name becomes the new folder");
	file_manager_test_check(
		window_fake_accessibility_find(&window_mock,"RAM disk",
			WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the bar offers a RAM disk action");
	/* One mouse click selects the image; the mountable entry gains a Mount button. */
	row=window_row("disk.img");
	file_manager_test_check(window_activate(window,row),
		"one click selects the disk image");
	file_manager_test_check(
		window_fake_accessibility_find(&window_mock,"Mount",
			WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a mountable selection gains a Mount button");
	file_manager_test_check(window_press(window,"Mount")&&
		window_mount_actions==1&&!strcmp(window_action_path,"/root/disk.img"),
		"the Mount button passes the selected image to the backend");
	file_manager_test_check(window_press(window,"RAM disk")&&
		window_ramdisk_actions==1,
		"the RAM disk button reaches the backend");
	file_manager_test_check(window_press(window,"Copy")&&
		window_wait_button(window,"Browse"),
		"the copy prompt can browse for a folder");
	file_manager_test_check(window_press(window,"Browse")&&
		window_wait_button(window,"Choose")&&
		window_fake_accessibility_find(&window_mock,"docs",
			WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the chooser shows folders and a confirm action");
	file_manager_test_check(window_press(window,"Back")&&
		window_press(window,"Cancel")&&!manager->chooser.visible,
		"the chooser closes without running an operation");
	/* A list longer than the window follows the keyboard cursor and no further. */
	window_listing_count=30;
	{
		struct window_event focus={.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN};
		int64_t docs_y=0;
		(void)files_event(&focus,NULL);
		window_key(window,KEY_F5);
		window_key(window,KEY_HOME);
		if((row=window_row("docs")))docs_y=row->y;
		window_key(window,KEY_DOWN);
		file_manager_test_check(row&&(row=window_row("docs"))&&row->y==docs_y,
			"moving to a row in view does not scroll the list");
		window_key(window,KEY_END);
		file_manager_test_check(window_row("tile-29.txt")!=NULL,"the list follows the cursor to the last row");
	}
	files_ui_destroy();
	aux_lv_window_destroy(window);
	file_manager_test_check(window_mock.closes==1,"the window closes once");
	window_fake_fini(&window_mock);
}
