/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../boot-config.h"
#include"../model.h"
#include"../store.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../gui/tests/window-fake.h"
#include"bcd-internal.h"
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
#define RESUME_GUID "{33333333-4444-5555-6666-777777777777}"
#define MEMDIAG_GUID "{44444444-5555-6666-7777-888888888888}"
#define INHERIT_GUID "{55555555-6666-7777-8888-999999999999}"
#define SECOND_GUID "{22222222-3333-4444-5555-666666666666}"
#define DISK_GUID "{aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee}"
#define PARTITION_GUID "{01234567-89ab-cdef-0123-456789abcdef}"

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
	bcd_guid bootmgr,resume,memdiag,inherit;
	uint32_t timeout=5;
	int result=-1;
	if(gui_test_prepare_bcd(TEST_STORE)<0||
		!bcd_guid_parse(BOOTMGR_GUID,&bootmgr)||
		!(store=bcd_store_open(TEST_STORE,true)))return -1;
	if(bcd_store_create_object(store,&bootmgr,0x10100002,
		"Windows Boot Manager")&&
		(loader=bcd_store_create_object(store,NULL,0x10200003,"Test Loader"))&&
		bcd_guid_parse(RESUME_GUID,&resume)&&
		bcd_store_create_object(store,&resume,0x10200004,"Resume")&&
		bcd_guid_parse(MEMDIAG_GUID,&memdiag)&&
		bcd_store_create_object(store,&memdiag,0x10200005,"Memory test")&&
		bcd_guid_parse(INHERIT_GUID,&inherit)&&
		bcd_store_create_object(store,&inherit,0x20200003,"Inherited loader")&&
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

static bool activate_list_item(aux_lv_window*window,const char*name){
	size_t length;
	const char*text;
	if(aux_lv_window_poll(window,250)<0)return false;
	length=strlen(name);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=
			&window_mock.accessibility_nodes[index];
		if((node->role!=WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM&&
			node->role!=WINDOW_ACCESSIBILITY_ROLE_BUTTON)||
			node->name_length!=length)continue;
		text=window_mock.accessibility_text+node->name_offset;
		if((size_t)node->name_offset+length>
			sizeof(window_mock.accessibility_text)||
			memcmp(text,name,length))continue;
		window_fake_accessibility_action(&window_mock,node->id,
			WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		check(aux_lv_window_dispatch_input(window)==0&&
			aux_lv_window_poll(window,250)==0,
			"the language list item accepts an accessibility activation");
		return true;
	}
	return false;
}

static void click_item(lv_obj_t*list,uint32_t index){
	lv_obj_t*item=list?lv_obj_get_child(list,(int32_t)index):NULL;
	if(item)lv_obj_send_event(item,LV_EVENT_CLICKED,NULL);
}
static void save_dialog(aux_lv_window*window){
	lv_obj_t*footer=app.dialog?lv_msgbox_get_footer(app.dialog):NULL;
	lv_obj_t*button=footer?lv_obj_get_child(footer,0):NULL;
	if(button)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	check(aux_lv_window_poll(window,250)==0,"the dialog change presents");
}

static void cancel_dialog(aux_lv_window*window){
	lv_obj_t*footer=app.dialog?lv_msgbox_get_footer(app.dialog):NULL;
	lv_obj_t*button=footer?lv_obj_get_child(footer,1):NULL;
	if(button)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	check(aux_lv_window_poll(window,250)==0,"the dialog cancel presents");
}

static bool select_app_item(uint32_t type,const char*key){
	if(!app.app_item_select)return false;
	for(size_t index=0;index<app.app_item_count;index++){
		bcd_object*object=app.app_items[index];
		if(bcd_object_type(object)!=type)continue;
		if(key&&strcmp(bcd_object_key(object),key))continue;
		lv_dropdown_set_selected(app.app_item_select,(uint32_t)index);
		lv_obj_send_event(app.app_item_select,LV_EVENT_VALUE_CHANGED,NULL);
		return app.app_item==object;
	}
	return false;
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

static bool find_label_text(lv_obj_t*object,const char*text){
	uint32_t count=object?lv_obj_get_child_count(object):0;
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*child=lv_obj_get_child(object,(int32_t)index);
		if(!child||lv_obj_check_type(child,&lv_textarea_class))continue;
		if(lv_obj_check_type(child,&lv_label_class)&&
			!strcmp(lv_label_get_text(child),text))return true;
		if(find_label_text(child,text))return true;
	}
	return false;
}

static bool dialog_shows_text(const char*text){
	return app.dialog&&text&&find_label_text(app.dialog,text);
}

static bool locale_raw_matches(const char*expected){
	hive_h*hive;
	hive_node_h objects,object,elements,element;
	hive_value_h value;
	hive_type type;
	size_t length=0,units;
	char*data;
	bool result=false;
	if(!(hive=hivex_open(TEST_STORE,0)))return false;
	objects=hivex_node_get_child(hive,hivex_root(hive),"Objects");
	object=objects?hivex_node_get_child(hive,objects,app.selected):0;
	elements=object?hivex_node_get_child(hive,object,"Elements"):0;
	element=elements?hivex_node_get_child(hive,elements,"12000005"):0;
	value=element?hivex_node_get_value(hive,element,"Element"):0;
	units=strlen(expected)+1;
	if(value&&hivex_value_type(hive,value,&type,&length)==0&&
		type==hive_t_REG_SZ&&length==units*2&&
		(data=hivex_value_value(hive,value,NULL,NULL))){
		result=true;
		for(size_t index=0;result&&index<units;index++){
			uint16_t unit=(uint16_t)((uint8_t)data[index*2]|
				((uint16_t)(uint8_t)data[index*2+1]<<8));
			uint16_t want=index+1<units?
				(uint16_t)(uint8_t)expected[index]:0;
			if(unit!=want)result=false;
		}
		free(data);
	}
	hivex_close(hive);
	return result;
}

static bool locale_raw_absent(void){
	hive_h*hive;
	hive_node_h objects,object,elements;
	bool result=false;
	if(!(hive=hivex_open(TEST_STORE,0)))return false;
	objects=hivex_node_get_child(hive,hivex_root(hive),"Objects");
	object=objects?hivex_node_get_child(hive,objects,app.selected):0;
	elements=object?hivex_node_get_child(hive,object,"Elements"):0;
	result=elements&&!hivex_node_get_child(hive,elements,"12000005");
	hivex_close(hive);
	return result;
}

static bool inject_corrupt_locale(void){
	static const char payload[]={
		'e',0,'n',0,'-',0,'U',0,'S',0,0,0,
		'd',0,'e',0,'-',0,'D',0,'E',0,0,0,
	};
	hive_set_value value={
		.key=(char*)"Element",.t=hive_t_REG_SZ,
		.len=sizeof(payload),.value=(char*)payload,
	};
	char temp[]="/tmp/boot-config-selftest-corrupt-XXXXXX";
	hive_h*hive=hivex_open(TEST_STORE,HIVEX_OPEN_WRITE);
	hive_node_h objects,object,elements,element;
	int descriptor;
	bool result=false;
	if(!hive)return false;
	objects=hivex_node_get_child(hive,hivex_root(hive),"Objects");
	object=objects?hivex_node_get_child(hive,objects,app.selected):0;
	elements=object?hivex_node_get_child(hive,object,"Elements"):0;
	element=elements?hivex_node_get_child(hive,elements,"12000005"):0;
	if(!element&&elements)element=hivex_node_add_child(hive,elements,"12000005");
	if(element&&hivex_node_set_value(hive,element,&value,0)==0&&
		(descriptor=mkstemp(temp))>=0){
		close(descriptor);
		result=hivex_commit(hive,temp,0)==0&&rename(temp,TEST_STORE)==0;
		if(!result)unlink(temp);
	}
	hivex_close(hive);
	return result;
}

static void test_locale_validation(void){
	static const char embedded[]={'e','n',0,'U','S'};
	static const uint8_t terminated[]={'e',0,'n',0,0,0};
	static const uint8_t trailer[]={'e',0,0,0,'n',0,0,0};
	static const uint8_t odd[]={'e',0,0};
	/* Legal subtags packed to exactly the Windows length limit. */
	static const char longest[]=
		"en-Latn-US-abcdefgh-ijklmnop-qrstuvwx-yz012345"
		"-67890abc-defghijk-lmnopqrs-u-01234567";
	check(sizeof(longest)-1==BCD_LOCALE_MAX_LENGTH,
		"the longest legal tag fills exactly the 84 character limit");
	check(bcd_locale_validate("zh-TW",5)==0&&
		bcd_locale_validate("en-US-u-ca-gregory",18)==0&&
		bcd_locale_validate(longest,sizeof(longest)-1)==0,
		"the locale validator accepts legal tags longer than 16 characters");
	check(bcd_locale_validate(longest,sizeof(longest))<0,
		"the locale validator enforces the 84 character Windows limit");
	check(bcd_locale_validate("",0)<0&&bcd_locale_validate(NULL,0)<0,
		"the locale validator rejects an empty tag");
	check(bcd_locale_validate("-en",3)<0&&bcd_locale_validate("en-",3)<0,
		"the locale validator rejects a leading or trailing hyphen");
	check(bcd_locale_validate("en--US",6)<0,
		"the locale validator rejects an empty subtag");
	check(bcd_locale_validate("en US",5)<0&&
		bcd_locale_validate("\xe4\xb8\xad\xe6\x96\x87",6)<0,
		"the locale validator rejects non ASCII characters");
	check(bcd_locale_validate(embedded,sizeof(embedded))<0,
		"the locale validator rejects an embedded NUL");
	check(bcd_locale_validate("a",1)<0&&
		bcd_locale_validate("123",3)<0&&
		bcd_locale_validate("abcd",4)<0&&
		bcd_locale_validate("abcdefghi",9)<0,
		"the locale validator rejects a primary subtag outside two to three or five to eight letters");
	check(bcd_locale_validate("en-123456789",12)<0&&
		bcd_locale_validate("en-abcdefghi",12)<0,
		"the locale validator rejects a subtag longer than eight characters");
	check(bcd_locale_validate("en-US-Latn",10)<0&&
		bcd_locale_validate("zh-yue",6)<0&&
		bcd_locale_validate("sl-rozaj-ROZAJ",14)<0,
		"the locale validator rejects subtags out of order or unsupported");
	check(bcd_locale_validate("en-u",4)<0&&
		bcd_locale_validate("en-a-b",6)<0&&
		bcd_locale_validate("en-u-x-private",14)<0&&
		bcd_locale_validate("en-u-ca-u-co",12)<0&&
		bcd_locale_validate("x",1)<0,
		"the locale validator rejects malformed extensions and private use");
	check(bcd_locale_validate("en-Latn-US",10)==0&&
		bcd_locale_validate("de-DE-1901",10)==0&&
		bcd_locale_validate("sl-rozaj-biske",14)==0,
		"the locale validator accepts script region and variant subtags in order");
	check(bcd_locale_validate("abcde",5)==0&&
		bcd_locale_validate("x-private",9)==0&&
		bcd_locale_validate("en-u-ca-x-private",17)==0,
		"the locale validator accepts reserved primaries and private use");
	check(bcd_locale_validate_utf16(terminated,sizeof(terminated))==0&&
		bcd_locale_validate_utf16(trailer,sizeof(trailer))<0&&
		bcd_locale_validate_utf16(odd,sizeof(odd))<0,
		"the raw locale validator demands one NUL terminated UTF-16 string");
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
		lv_obj_get_child_count(app.detail)>=8,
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
	click_item(app.detail,5);
	check(app.dialog&&
		app.dialog_kind==BOOT_CONFIG_DIALOG_PATH,"an absent path opens for editing");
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
	lv_obj_t*locale_item=lv_obj_get_child(app.detail,6);
	if(locale_item)lv_obj_send_event(locale_item,LV_EVENT_CLICKED,NULL);
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_LOCALE,
		"the preferred locale opens for custom editing");
	if(app.dialog&&app.input)
		check(lv_textarea_get_max_length(app.input)==BCD_LOCALE_MAX_LENGTH,
			"locale input accepts every legal tag up to the Windows limit");
	{
		static const char*const rejected[]={
			"-en-US","en-US-","en--US","en US","en_US",
			"\xe4\xb8\xad\xe6\x96\x87",
		};
		for(size_t index=0;index<sizeof(rejected)/sizeof(*rejected);index++){
			if(!app.dialog||!app.input){
				locale_item=lv_obj_get_child(app.detail,6);
				if(locale_item)lv_obj_send_event(locale_item,
					LV_EVENT_CLICKED,NULL);
			}
			if(!app.dialog||!app.input){
				check(false,"the locale dialog reopens for the next input");
				break;
			}
			lv_textarea_set_text(app.input,rejected[index]);
			save_dialog(window);
			check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_LOCALE,
				"an invalid language tag keeps the dialog open");
			check(dialog_shows_text(_("Invalid language tag")),
				"an invalid language tag reports a locale specific error");
			check(locale_raw_absent(),
				"a rejected language tag never reaches the store");
		}
	}
	if(!app.dialog||!app.input){
		locale_item=lv_obj_get_child(app.detail,6);
		if(locale_item)lv_obj_send_event(locale_item,LV_EVENT_CLICKED,NULL);
	}
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"en-US-u-ca-gregory");
		save_dialog(window);
	}
	check(!app.dialog,"a valid long language tag saves and closes the dialog");
	check(locale_raw_matches("en-US-u-ca-gregory"),
		"the long tag is stored as one NUL terminated REG_SZ string");
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_element*element=object?bcd_object_element_by_type(object,0x12000005):NULL;
		char*text=element?bcd_element_string(element):NULL;
		check(text&&!strcmp(text,"en-US-u-ca-gregory"),
			"the GUI creates and saves the custom preferred locale");
		free(text),bcd_store_close(reopened);
	}
	locale_item=lv_obj_get_child(app.detail,6);
	if(locale_item)lv_obj_send_event(locale_item,LV_EVENT_CLICKED,NULL);
	check(app.dialog&&app.input&&
		!strcmp(lv_textarea_get_text(app.input),"en-US-u-ca-gregory"),
		"reopening the editor presents the stored custom preferred locale");
	if(app.dialog)save_dialog(window);
	locale_item=lv_obj_get_child(app.detail,6);
	if(locale_item)lv_obj_scroll_to_view(locale_item,LV_ANIM_OFF);
	check(activate_list_item(window,"Edit language"),
		"the language row is reachable through accessibility");
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_LOCALE,
		"accessibility activation opens the locale dialog");
	if(app.dialog)save_dialog(window);
	check(locale_raw_matches("en-US-u-ca-gregory"),
		"resaving the presented locale preserves every UTF-16 code unit");
	locale_item=lv_obj_get_child(app.detail,6);
	if(locale_item)lv_obj_send_event(locale_item,LV_EVENT_CLICKED,NULL);
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"");
		save_dialog(window);
	}
	check(!app.dialog,"saving an empty language closes the dialog");
	check(locale_raw_absent(),
		"an empty language removes the element instead of an empty REG_SZ");
	check(inject_corrupt_locale(),
		"inject a corrupt locale with data after the terminator");
	check(boot_config_open(&app,TEST_STORE)==0,
		"the store reloads with the corrupt locale in place");
	boot_config_build(screen,&app);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	{
		lv_obj_t*row=lv_obj_get_child(app.list,1);
		if(row)lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
		aux_lv_tick(33);
		aux_lv_timer_handler();
	}
	locale_item=lv_obj_get_child(app.detail,6);
	if(locale_item)lv_obj_send_event(locale_item,LV_EVENT_CLICKED,NULL);
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_LOCALE,
		"a corrupt stored locale still opens the editor");
	check(app.dialog&&app.input&&!lv_textarea_get_text(app.input)[0],
		"a corrupt stored locale is not silently truncated into the editor");
	check(dialog_shows_text(_("Stored language is invalid")),
		"a corrupt stored locale reports a locale specific error");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"zh-TW");
		save_dialog(window);
	}
	check(locale_raw_matches("zh-TW"),
		"a valid language replaces the corrupt stored locale");
	lv_obj_t*device_item=lv_obj_get_child(app.detail,7);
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
	device_item=lv_obj_get_child(app.detail,7);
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
		device_item=lv_obj_get_child(app.detail,7);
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
	check(activate(window,"Edit application items"),
		"the application item editor is reachable");
	check(app.dialog_kind==BOOT_CONFIG_DIALOG_APP_ITEM&&app.app_item_count>=4,
		"the application item editor lists all item classes");
	check(select_app_item(0x20200003,INHERIT_GUID),
		"the inherited application can be selected");
	if(app.app_item){
		lv_textarea_set_text(app.app_item_title,"Inherited loader settings");
		lv_textarea_set_text(app.app_item_language,"de-DE");
		lv_textarea_set_text(app.app_item_inherited,
			"{11111111-2222-3333-4444-555555555555}\n"
			SECOND_GUID);
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,INHERIT_GUID):NULL;
		bcd_element*language=object?bcd_object_element_by_type(object,0x12000005):NULL;
		bcd_element*inherited=object?bcd_object_element_by_type(object,0x14000006):NULL;
		char*value=language?bcd_element_string(language):NULL;
		char**strings=inherited?bcd_element_strings(inherited):NULL;
		char*description=object?bcd_object_description(object):NULL;
		check(description&&!strcmp(description,"Inherited loader settings")&&
			value&&!strcmp(value,"de-DE")&&strings&&strings[0]&&strings[1]&&
			!strings[2],
			"application title, language and inheritance persist");
		free(description),free(value);
		if(strings){free(strings[0]),free(strings[1]),free(strings);}
		bcd_store_close(reopened);
	}
	check(activate(window,"Edit application items")&&
		select_app_item(0x10200005,MEMDIAG_GUID),
		"the memory diagnostic item can be selected");
	if(app.dialog){
		lv_textarea_set_text(app.app_item_pass_count,"2");
		lv_textarea_set_text(app.app_item_failure_count,"1");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,MEMDIAG_GUID):NULL;
		uint64_t pass=bcd_element_number(
			object?bcd_object_element_by_type(object,0x25000001):NULL,0);
		uint64_t failure=bcd_element_number(
			object?bcd_object_element_by_type(object,0x25000003):NULL,0);
		check(pass==2&&failure==1,"memory diagnostic counters persist as integers");
		bcd_store_close(reopened);
	}
	check(activate(window,"Edit application items")&&
		select_app_item(0x10200004,RESUME_GUID),
		"the resume item can be selected");
	if(app.dialog){
		lv_obj_add_state(app.app_item_resume_custom,LV_STATE_CHECKED);
		lv_obj_add_state(app.app_item_resume_debug,LV_STATE_CHECKED);
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,RESUME_GUID):NULL;
		check(object&&bcd_object_boolean(object,0x26000003,false)&&
			bcd_object_boolean(object,0x26000006,false),
			"resume settings persist as booleans");
		bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot settings"),
		"the boot manager settings editor is reachable");
	if(app.dialog){
		lv_textarea_set_text(app.info_description,"Boot choices");
		lv_textarea_set_text(app.info_timeout,"9");
		lv_textarea_set_text(app.info_language,"fr-FR");
		lv_textarea_set_text(app.info_default,MEMDIAG_GUID);
		lv_textarea_set_text(app.info_resume,RESUME_GUID);
		lv_obj_add_state(app.info_boot_menu,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_integrity,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_no_error,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_attempt_resume,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_process_actions,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_persist_sequence,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_advanced_options,LV_STATE_CHECKED);
		lv_obj_add_state(app.info_options_edit,LV_STATE_CHECKED);
		check(app.info_display_order&&
			strlen(lv_textarea_get_text(app.info_display_order))==77,
			"the settings dialog presents both display order entries");
		save_dialog(window);
	}
	check(!app.dialog,"boot settings save closes the dialog");
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*manager=reopened?bcd_store_boot_manager(reopened):NULL;
		bcd_element*language=manager?bcd_object_element_by_type(manager,0x12000005):NULL;
		uint32_t timeout=0;
		char*value=language?bcd_element_string(language):NULL;
		char*description=manager?bcd_object_description(manager):NULL;
		bcd_guid resume,expected_resume;
		bcd_object*default_object=bcd_store_default_object(reopened);
		bcd_object**display_order=bcd_store_display_order(reopened);
		size_t display_count=0;
		bcd_element*resume_element=manager?bcd_object_element_by_type(
			manager,0x23000006):NULL;
		if(display_order)while(display_order[display_count])display_count++;
		check(manager&&description&&!strcmp(description,"Boot choices")&&
			value&&!strcmp(value,"fr-FR")&&
			bcd_store_timeout(reopened,&timeout)==0&&timeout==9,
			"boot manager title, timeout and language persist");
		check(bcd_object_boolean(manager,0x26000020,false)&&
			bcd_object_boolean(manager,0x16000048,false)&&
			bcd_object_boolean(manager,0x26000021,false)&&
			bcd_object_boolean(manager,0x26000005,false)&&
			bcd_object_boolean(manager,0x26000028,false)&&
			bcd_object_boolean(manager,0x26000031,false)&&
			bcd_object_boolean(manager,0x16000040,false)&&
			bcd_object_boolean(manager,0x16000041,false),
			"boot manager switches persist");
		{
			char detail[256];
			snprintf(detail,sizeof(detail),"default=%s expected=%s status=%s",
				default_object?bcd_object_key(default_object):"(null)",
				MEMDIAG_GUID,app.status);
			check(default_object&&
				!strcmp(bcd_object_key(default_object),MEMDIAG_GUID),detail);
		}
		check(resume_element&&bcd_element_guid(resume_element,&resume)&&
			bcd_guid_parse(RESUME_GUID,&expected_resume)&&
			bcd_guid_equal(&resume,&expected_resume),
			"the boot manager resume reference persists");
		check(display_count==2,
			"an unchanged settings save keeps both display order entries");
		free(display_order),free(description),free(value);
		bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot settings"),
		"reopen boot settings for invalid references");
	if(app.dialog){
		lv_textarea_set_text(app.info_default,
			"{deaddead-dead-dead-dead-deaddeaddead}");
		save_dialog(window);
	}
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_INFO&&
		dialog_shows_text(_("Invalid default object reference")),
		"an invalid default reference keeps the settings dialog open");
	if(app.dialog)cancel_dialog(window);
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_default_object(reopened):NULL;
		{
			char detail[256];
			snprintf(detail,sizeof(detail),"default=%s expected=%s status=%s",
				object?bcd_object_key(object):"(null)",MEMDIAG_GUID,app.status);
			check(object&&!strcmp(bcd_object_key(object),MEMDIAG_GUID),detail);
		}
		bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot data"),"the boot data editor is reachable");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,1);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,3);
		lv_textarea_set_text(app.data_container,"boot");
		lv_textarea_set_text(app.data_path,"\\sources\\boot.wim");
		lv_textarea_set_text(app.data_options,SECOND_GUID);
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_device*device=object?bcd_element_device(
			bcd_object_element_by_type(object,0x21000001)):NULL;
		char*path=device?bcd_device_path(device):NULL;
		check(device&&device->type==BCD_DEVICE_DISK&&
			device->local_type==BCD_LOCAL_RAMDISK&&path&&
			!strcmp(path,"\\sources\\boot.wim"),
			"the GUI writes a WIM image to the OS device element");
		free(path),bcd_device_free(device),bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot data"),"reopen boot data for VHD");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,1);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,5);
		lv_textarea_set_text(app.data_container,"boot");
		lv_textarea_set_text(app.data_path,"\\vhds\\system.vhdx");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_device*device=object?bcd_element_device(
			bcd_object_element_by_type(object,0x21000001)):NULL;
		char*path=device?bcd_device_path(device):NULL;
		check(device&&bcd_device_get_kind(device)==BCD_DEVICE_KIND_VHD&&path&&
			!strcmp(path,"\\vhds\\system.vhdx"),
			"the GUI writes a VHD image with its container and path");
		free(path),bcd_device_free(device),bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot data"),"reopen boot data for GPT disk");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,1);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,6);
		lv_textarea_set_text(app.data_disk,DISK_GUID);
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_device*device=object?bcd_element_device(
			bcd_object_element_by_type(object,0x21000001)):NULL;
		check(device&&bcd_device_get_kind(device)==BCD_DEVICE_KIND_GPT_DISK,
			"the GUI writes a GPT whole-disk device");
		bcd_device_free(device),bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot data"),"reopen boot data for MBR disk");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,1);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,7);
		lv_textarea_set_text(app.data_signature,"78563412");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_device*device=object?bcd_element_device(
			bcd_object_element_by_type(object,0x21000001)):NULL;
		check(device&&bcd_device_get_kind(device)==BCD_DEVICE_KIND_MBR_DISK&&
			device->disk_signature==0x78563412,
			"the GUI writes an MBR whole-disk device");
		bcd_device_free(device),bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot data"),"the boot data editor reopens");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,0);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,4);
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_device*device=object?bcd_element_device(
			bcd_object_element_by_type(object,0x11000001)):NULL;
		check(device&&device->type==BCD_DEVICE_LOCATE&&
			device->local_type==BCD_LOCAL_VIRTUAL_DISK,
			"the GUI writes a virtual disk to the application device element");
		bcd_device_free(device),bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot data"),"reopen boot data for validation");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,0);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,2);
		lv_textarea_set_text(app.data_signature,"not-hex");
		lv_textarea_set_text(app.data_offset,"0");
		save_dialog(window);
	}
	check(!app.dialog&&app.status[0],
		"invalid MBR boot data is rejected with a status message");
	check(activate(window,"Edit application items")&&
		select_app_item(0x20200003,INHERIT_GUID),
		"select the inherited item for a failed multi-write");
	if(app.dialog){
		lv_textarea_set_text(app.app_item_title,"Leaked fault title");
		lv_textarea_set_text(app.app_item_language,"fr-FR");
		lv_textarea_set_text(app.app_item_inherited,
			"{11111111-2222-3333-4444-555555555555}");
		bcd_store_test_fail_writes_after(app.store,2);
		save_dialog(window);
	}
	check(activate(window,"Edit boot timeout"),"save after the failed item write");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"13");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,INHERIT_GUID):NULL;
		char*description=object?bcd_object_description(object):NULL;
		bcd_element*language=object?bcd_object_element_by_type(object,0x12000005):NULL;
		char*value=language?bcd_element_string(language):NULL;
		check(description&&!strcmp(description,"Inherited loader settings")&&
			value&&!strcmp(value,"de-DE"),
			"a failed item write rolls back every pending value");
		free(description),free(value),bcd_store_close(reopened);
	}
	check(activate(window,"Edit application items")&&
		select_app_item(0x20200003,INHERIT_GUID),
		"select the inherited item for invalid locale");
	if(app.dialog){
		lv_textarea_set_text(app.app_item_title,"Leaked locale title");
		lv_textarea_set_text(app.app_item_language,"en_US");
		lv_textarea_set_text(app.app_item_inherited,
			"{11111111-2222-3333-4444-555555555555}");
		save_dialog(window);
	}
	check(app.dialog&&app.dialog_kind==BOOT_CONFIG_DIALOG_APP_ITEM,
		"an invalid item locale keeps its dialog open");
	if(app.dialog)cancel_dialog(window);
	check(activate(window,"Edit boot timeout"),"save after invalid item locale");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"16");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,INHERIT_GUID):NULL;
		char*description=object?bcd_object_description(object):NULL;
		bcd_element*language=object?bcd_object_element_by_type(object,0x12000005):NULL;
		char*value=language?bcd_element_string(language):NULL;
		check(description&&!strcmp(description,"Inherited loader settings")&&
			value&&!strcmp(value,"de-DE"),
			"an invalid item locale never leaks a pending title");
		free(description),free(value),bcd_store_close(reopened);
	}
	check(activate(window,"Edit boot settings"),
		"open settings for a failed multi-write");
	if(app.dialog){
		lv_textarea_set_text(app.info_description,"Leaked boot settings");
		lv_textarea_set_text(app.info_timeout,"23");
		lv_textarea_set_text(app.info_language,"fr-FR");
		bcd_store_test_fail_writes_after(app.store,2);
		save_dialog(window);
	}
	check(activate(window,"Edit boot timeout"),"save after the failed settings write");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"14");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*manager=reopened?bcd_store_boot_manager(reopened):NULL;
		char*description=manager?bcd_object_description(manager):NULL;
		uint32_t timeout=0;
		check(description&&!strcmp(description,"Boot choices")&&
			bcd_store_timeout(reopened,&timeout)==0&&timeout==14,
			"a failed settings write rolls back every pending value");
		free(description),bcd_store_close(reopened);
	}
	{
		bcd_object*object=bcd_store_object(app.store,app.selected);
		bcd_element*element;
		check(object&&bcd_object_set_string(object,0x12000030,"existing loader arguments")==0&&
			bcd_store_commit(app.store)==0,"prepare existing loader arguments");
		element=object?bcd_object_element_by_type(object,0x21000001):NULL;
		if(element)check(bcd_object_delete_element(object,element)==0&&
			bcd_store_commit(app.store)==0,"prepare an absent OS device");
	}
	check(activate(window,"Edit boot data"),"open boot data for an absent element");
	if(app.dialog){
		lv_dropdown_set_selected(app.data_element,1);
		lv_obj_send_event(app.data_element,LV_EVENT_VALUE_CHANGED,NULL);
		lv_dropdown_set_selected(app.data_type,2);
		lv_textarea_set_text(app.data_signature,"not-hex");
		lv_textarea_set_text(app.data_offset,"0");
		save_dialog(window);
	}
	check(activate(window,"Edit boot timeout"),"save after rejected boot data");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"15");
		save_dialog(window);
	}
	{
		bcd_store*reopened=bcd_store_open(TEST_STORE,false);
		bcd_object*object=reopened?bcd_store_object(reopened,app.selected):NULL;
		bcd_element*arguments=object?bcd_object_element_by_type(object,0x12000030):NULL;
		char*value=arguments?bcd_element_string(arguments):NULL;
		check(object&&!bcd_object_element_by_type(object,0x21000001),
			"rejected boot data never leaves an empty device element");
		check(value&&!strcmp(value,"existing loader arguments"),
			"boot data edits preserve existing application arguments");
		free(value);
		bcd_store_close(reopened);
	}
	boot_config_destroy(&app);
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
	check(timeout_is_binary(15),"the timeout is stored as a binary eight-byte integer");
}

static void test_extra_data_validation(void){
	static boot_config_memory_region region={.base=UINT64_MAX,.size=1};
	static boot_config_efi_data efi;
	static boot_config_linux_data linux_data={.initrd_count=1};
	check(boot_config_memory_region_validate(&region)<0&&errno==EOVERFLOW,
		"memory regions reject overflowing ranges");
	strcpy(efi.path,"\\EFI\\Linux\\kernel.efi");
	strcpy(efi.firmware_volume_guid,"{12345678-1234-1234-1234-123456789abc}");
	check(boot_config_efi_data_validate(&efi)<0,
		"EFI extra data rejects conflicting path and firmware GUID");
	efi.path[0]=0;
	check(boot_config_efi_data_validate(&efi)==0,
		"EFI extra data accepts a complete firmware volume GUID");
	check(boot_config_linux_data_validate(&linux_data)<0,
		"Linux extra data rejects an empty initrd member");
	memset(&efi,0,sizeof(efi));
	efi.firmware_volume_guid[0]='{';
	check(boot_config_efi_data_validate(&efi)<0,
		"EFI extra data rejects malformed firmware volume GUID text");
	memset(&efi,0,sizeof(efi));
	memset(efi.options,'x',sizeof(efi.options)-1);
	efi.options[sizeof(efi.options)-1]=0;
	check(boot_config_efi_data_validate(&efi)==0,
		"EFI extra data accepts the complete options buffer");
	efi.options[sizeof(efi.options)-1]='x';
	check(boot_config_efi_data_validate(&efi)<0,
		"EFI extra data rejects an unterminated options buffer");
	linux_data.initrd_count=0;
	linux_data.dtbo_count=0;
	strcpy(linux_data.abootimg,"\\EFI\\Linux\\boot.efi");
	check(boot_config_linux_data_validate(&linux_data)==0,
		"Linux extra data treats optional initrd and overlay as absent");
	linux_data.initrd_count=1;
	memset(linux_data.initrd[0],'x',sizeof(linux_data.initrd[0]));
	check(boot_config_linux_data_validate(&linux_data)<0,
		"Linux extra data rejects an unterminated initrd path");
}

/* What the XML front end relies on: no write without a change, and refusals. */
static void test_model_rules(void){
	bcd_store*store;
	bcd_object*manager,*loader,**order;
	bcd_boot_info info={0};
	boot_app_item item={.resume_custom=-1,.resume_debug=-1};
	size_t count=0;
	if(prepare_store()<0||!(store=bcd_store_open(TEST_STORE,true))){
		check(false,"make the model fixture");
		return;
	}
	manager=bcd_store_object(store,"{bootmgr}");
	order=boot_order(store,&count);
	loader=order&&count?order[0]:NULL;
	check(manager&&!boot_object_is_entry(manager),
		"the boot manager is not an entry");
	check(loader&&boot_object_is_entry(loader),"an OS loader is an entry");
	check(count==1&&order[0]!=manager,"the list holds the display order only");
	check(boot_app_item_apply(loader,&item)==0&&!bcd_store_dirty(store),
		"an untouched application item writes nothing");
	check(bcd_store_read_boot_info(store,&info)==0&&
		bcd_store_write_boot_info_fields(store,&info,0)==0&&
		!bcd_store_dirty(store),"untouched boot settings write nothing");
	bcd_boot_info_clear(&info);
	free(order);
	bcd_store_close(store);
	unlink(TEST_STORE);
}

static int model_apply_at(
	const char*operation,const char*id,const char*stamp,int occurrence,int delta
){
	size_t count=0;
	const script_api*apis=boot_config_model_apis(&count),*apply=NULL;
	script_value args[3]={{0}},result={0};
	int rc=-1,saved;
	for(size_t index=0;index<count;index++)
		if(!strcmp(apis[index].name,"bcd.apply"))apply=&apis[index];
	args[0].value=ipcbus_value_string(TEST_STORE);
	args[1].value=ipcbus_value_string(operation);
	args[2].value=ipcbus_value_map();
	if(apply&&args[2].value&&
		!ipcbus_value_set(args[2].value,"id",ipcbus_value_string(id))&&
		!ipcbus_value_set(args[2].value,"stamp",ipcbus_value_string(stamp))&&
		!ipcbus_value_set(args[2].value,"occurrence",ipcbus_value_int(occurrence))&&
		!ipcbus_value_set(args[2].value,"delta",ipcbus_value_int(delta)))
		rc=apply->call(NULL,args,3,&result);
	saved=errno;
	for(size_t index=0;index<3;index++)ipcbus_value_free(args[index].value);
	ipcbus_value_free(result.value);
	errno=saved;
	return rc;
}

static int model_apply(const char*operation,const char*id,const char*stamp){
	return model_apply_at(operation,id,stamp,0,0);
}

/* The order as letters: a is the first entry, b any other. */
static bool order_is(const char*first,const char*expected){
	bcd_store*store=bcd_store_open(TEST_STORE,false);
	bcd_object**order=store?bcd_store_display_order(store):NULL;
	size_t count=0;
	bool same=order!=NULL;
	for(;same&&order[count];count++)
		same=count<strlen(expected)&&
			expected[count]==(strcmp(bcd_object_key(order[count]),first)?'b':'a');
	same=same&&count==strlen(expected);
	free(order);
	if(store)bcd_store_close(store);
	return same;
}

static int model_apply_now(
	const char*operation,const char*id,int occurrence,int delta
){
	char stamp[USER_FILE_STAMP_MAX];
	if(user_file_stamp(TEST_STORE,stamp,sizeof(stamp))<0)return -1;
	return model_apply_at(operation,id,stamp,occurrence,delta);
}

/* An entry listed twice: a move takes the appearance it names, delete both. */
static void test_model_duplicates(void){
	bcd_store*store;
	bcd_object*first=NULL,*other=NULL,**order=NULL;
	char id[40]="";
	size_t count=0;
	bool made=false;
	if(prepare_store()<0||!(store=bcd_store_open(TEST_STORE,true))){
		check(false,"make the duplicate fixture");
		return;
	}
	if((order=boot_order(store,&count))&&count&&(first=order[0])&&
		(other=bcd_store_create_object(store,NULL,0x10200003,"Other"))){
		bcd_object*twice[]={first,first,other};
		snprintf(id,sizeof(id),"%s",bcd_object_key(first));
		made=!bcd_store_set_display_order(store,twice,3)&&!bcd_store_commit(store);
	}
	free(order);
	bcd_store_close(store);
	check(made,"list an entry twice");
	check(!model_apply_now("move",id,1,1)&&order_is(id,"aba"),
		"the second appearance moves down");
	check(!model_apply_now("move",id,1,-1)&&order_is(id,"aab"),
		"and back up");
	check(!model_apply_now("move",id,0,1)&&order_is(id,"aab"),
		"passing itself changes nothing");
	errno=0;
	check(model_apply_now("move",id,2,-1)<0&&errno==EINVAL&&order_is(id,"aab"),
		"there is no third appearance");
	check(!model_apply_now("delete",id,0,0)&&order_is(id,"b"),
		"deleting removes every appearance");
	unlink(TEST_STORE);
}

/* The XML front end's refusals leave the file as it is. */
static void test_model_apis(void){
	char shown[USER_FILE_STAMP_MAX],after[USER_FILE_STAMP_MAX];
	if(prepare_store()<0||user_file_stamp(TEST_STORE,shown,sizeof(shown))<0){
		check(false,"make the model API fixture");
		return;
	}
	errno=0;
	check(model_apply("delete","{bootmgr}",shown)<0&&errno==EPERM,
		"the boot manager is not deleted");
	errno=0;
	check(model_apply("default","{bootmgr}",shown)<0&&errno==EPERM,
		"the boot manager does not become the default");
	errno=0;
	check(model_apply("default","{bootmgr}","outdated")<0&&errno==ESTALE,
		"an outdated view is refused");
	check(user_file_stamp(TEST_STORE,after,sizeof(after))==0&&!strcmp(shown,after),
		"a refused change writes nothing");
	unlink(TEST_STORE);
}

int main(void){
	(void)textdomain("boot-config");
	test_model_rules();
	test_model_apis();
	test_model_duplicates();
	check(prepare_store()==0,"generate a BCD store fixture");
	test_locale_validation();
	test_window();
	test_extra_data_validation();
	unlink(TEST_STORE);
	if(failures){
		printf("boot-config selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("boot-config selftest: all checks passed");
	return 0;
}
