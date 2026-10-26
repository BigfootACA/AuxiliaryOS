/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../boot-config.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<hivex.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define TEST_STORE "/tmp/boot-config-selftest.hive"
#define BOOTMGR_GUID "{9dea862c-5cdd-4e70-acc1-f32b344d4795}"

static unsigned failures;
static window_fake window_mock;
static boot_config_app app;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int prepare_store(void){
	bcd_store*store;
	bcd_object*loader;
	bcd_guid bootmgr;
	uint32_t timeout=5;
	int result=-1;
	if(gui_test_prepare_bcd(TEST_STORE)<0||
		!bcd_guid_parse(BOOTMGR_GUID,&bootmgr)||
		!(store=bcd_store_open(TEST_STORE,true)))return -1;
	if(bcd_store_create_object(store,&bootmgr,0x10100002,
		"Windows Boot Manager")&&
		(loader=bcd_store_create_object(store,NULL,0x10200003,"Test Loader"))&&
		bcd_store_set_default(store,loader)==0&&
		bcd_store_set_timeout(store,timeout)==0&&
		bcd_store_set_display_order(store,&loader,1)==0&&
		bcd_store_commit(store)==0)result=0;
	bcd_store_close(store);
	return result;
}

static const struct window_accessibility_node*find_button(const char*name){
	return window_fake_accessibility_find(&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON);
}

static bool activate(aux_lv_window*window,const char*name){
	if(aux_lv_window_poll(window,250)<0)return false;
	const struct window_accessibility_node*node=find_button(name);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,
		WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,250)==0;
}

static void save_dialog(aux_lv_window*window){
	lv_obj_t*footer=app.dialog?lv_msgbox_get_footer(app.dialog):NULL;
	lv_obj_t*button=footer?lv_obj_get_child(footer,0):NULL;
	if(button)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	check(aux_lv_window_poll(window,250)==0,"the dialog change presents");
}

static bool timeout_is_binary(uint32_t expected){
	hive_h*hive;
	hive_node_h objects,bootmgr,elements,element;
	hive_value_h value;
	hive_type type;
	size_t length=0;
	bool result=false;
	if(!(hive=hivex_open(TEST_STORE,0)))return false;
	if((objects=hivex_node_get_child(hive,hivex_root(hive),"Objects"))&&
		(bootmgr=hivex_node_get_child(hive,objects,BOOTMGR_GUID))&&
		(elements=hivex_node_get_child(hive,bootmgr,"Elements"))&&
		(element=hivex_node_get_child(hive,elements,"25000004"))&&
		(value=hivex_node_get_value(hive,element,"Element"))&&
		hivex_value_type(hive,value,&type,&length)==0){
		char*data=hivex_value_value(hive,value,NULL,NULL);
		uint64_t actual=0;
		for(size_t index=0;data&&index<length&&index<8;index++)
			actual|=(uint64_t)(uint8_t)data[index]<<(index*8);
		result=data&&type==hive_t_REG_BINARY&&length==8&&actual==expected;
		free(data);
	}
	hivex_close(hive);
	return result;
}

static void test_window(void){
	struct aux_lv_window_create options={
		.width=820,
		.height=560,
		.title="Boot Configuration",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	uint32_t timeout=0;
	window_fake_init(&window_mock,1024,768);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a boot configuration window");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	check(boot_config_init(&app,NULL)==0&&!app.open,"desktop launch starts without a BCD store");
	boot_config_build(screen,&app);
	check(aux_lv_window_poll(window,250)==0&&activate(window,"New boot entry")&&!app.dialog,
		"empty window disables entry editing");
	check(activate(window,"Open"),"empty window offers Open");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,TEST_STORE);
		save_dialog(window);
	}
	check(app.open,"Open dialog loads the selected store");
	check(boot_config_open(&app,"/missing/store.bcd")<0&&app.open,
		"failed store Open preserves the previous store");
	boot_config_build(screen,&app);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&aux_lv_window_poll(window,0)==0,
		"the boot configuration window presents");
	check(app.order_count==1&&lv_obj_get_child_count(app.list)==1&&
		lv_obj_get_child_count(app.detail)>=7,
		"the entry list and details show the store");
	check(find_button("New boot entry")&&find_button("Copy boot entry")&&
		find_button("Delete boot entry")&&find_button("Set default boot entry")&&
		find_button("Move entry up")&&find_button("Move entry down")&&
		find_button("Edit boot timeout"),
		"the toolbar actions have accessibility names");
	check(activate(window,"Edit boot timeout"),"activate the timeout action");
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_TIMEOUT,
		"the timeout action opens its dialog");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"12");
		save_dialog(window);
		check(bcd_store_timeout(app.store,&timeout)==0&&timeout==12,
			"the dialog saves the timeout");
	}
	check(activate(window,"New boot entry"),"activate the new entry action");
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_CREATE,
		"the new entry action opens its dialog");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"GUI Loader");
		save_dialog(window);
		aux_lv_tick(33);
		aux_lv_timer_handler();
		check(app.order_count==2,"the dialog creates a boot entry");
	}
	lv_obj_t*path_item=lv_obj_get_child(app.detail,5);
	if(path_item)lv_obj_send_event(path_item,LV_EVENT_CLICKED,NULL);
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_PATH,"an absent path opens for editing");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"\\Windows\\loader.efi");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_element*element=object?bcd_object_element_by_type(object,0x12000002):NULL;
		char*text=element?bcd_element_string(element):NULL;
		check(text&&!strcmp(text,"\\Windows\\loader.efi"),"the GUI creates and saves the complete path string");
		free(text),bcd_store_close(reopened);
	}
	lv_obj_t*device_item=lv_obj_get_child(app.detail,6);
	if(device_item)lv_obj_send_event(device_item,LV_EVENT_CLICKED,NULL);
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_DEVICE,"open an absent device for invalid editing");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"invalid device");
		save_dialog(window);
	}
	check(app.status[0],"invalid device input reports an error");
	check(activate(window,"Edit boot timeout"),"save another setting after the invalid device edit");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"12");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		check(object&&!bcd_object_element_by_type(object,0x11000001),
			"later GUI saves never persist a device from rejected text");
		bcd_store_close(reopened);
	}
	device_item=lv_obj_get_child(app.detail,6);
	if(device_item)lv_obj_send_event(device_item,LV_EVENT_CLICKED,NULL);
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_DEVICE,"entry device opens for editing");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"locate=ramdisk");
		save_dialog(window);
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_device*device=object?bcd_element_device(bcd_object_element_by_type(object,0x11000001)):NULL;
		check(device&&device->type==BCD_DEVICE_LOCATE&&device->local_type==BCD_LOCAL_RAMDISK,
			"GUI device edits persist after reopening the store");
		bcd_device_free(device),bcd_store_close(reopened);
	}
	{
		static uint8_t mbr[BCD_DEVICE_SIZE];
		mbr[0x10]=6,mbr[0x18]=0x48,mbr[0x34]=1;
		mbr[0x20]=0x88,mbr[0x21]=0x77,mbr[0x22]=0x66,mbr[0x23]=0x55;
		mbr[0x24]=0x44,mbr[0x25]=0x33,mbr[0x26]=0x22,mbr[0x27]=0x11;
		mbr[0x38]=0x12,mbr[0x39]=0x34,mbr[0x3a]=0x56,mbr[0x3b]=0x78;
		mbr[0]=0x42,mbr[0x14]=0x20,mbr[0x30]=0x5a,mbr[0x54]=0xa5;
		bcd_object*object=bcd_store_object(app.store,app.selected);
		bcd_element*element=bcd_object_element_by_type(object,0x11000001);
		check(element&&bcd_element_set_binary(element,mbr,sizeof(mbr))==0&&
			bcd_store_commit(app.store)==0,"prepare an independent MBR for the GUI");
		boot_config_build(screen,&app);
		device_item=lv_obj_get_child(app.detail,6);
		if(device_item)lv_obj_send_event(device_item,LV_EVENT_CLICKED,NULL);
		check(app.dialog&&app.input&&!strncmp(lv_textarea_get_text(app.input),"partition=mbr:",14),
			"the GUI identifies MBR signature and offset instead of GPT GUIDs");
		if(app.dialog)save_dialog(window);
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		object=reopened?bcd_store_object(reopened,app.selected):NULL;
		element=object?bcd_object_element_by_type(object,0x11000001):NULL;
		size_t length;
		void*data=element?bcd_element_data(element,&length):NULL;
		check(data&&length==sizeof(mbr)&&!memcmp(data,mbr,sizeof(mbr)),
			"GUI save without changes preserves MBR style, identities and every opaque byte");
		free(data),bcd_store_close(reopened);
	}
	boot_config_destroy(&app);
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
	check(timeout_is_binary(12),"the timeout is stored as a binary eight-byte integer");
}

int main(void){
	(void)textdomain("boot-config");
	check(prepare_store()==0,"generate a BCD store fixture");
	test_window();
	unlink(TEST_STORE);
	if(failures){
		printf("boot-config selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("boot-config selftest: all checks passed");
	return 0;
}
