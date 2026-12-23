/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../registry-editor.h"
#include"../model.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define TEST_HIVE "/tmp/registry-editor-selftest.hive"
#define TEST_REG "/tmp/registry-editor-selftest.reg"

static unsigned failures;
static window_fake window_mock;
static registry_editor_app app;
static char long_name[400],deep_path[2000];
static const uint16_t multi[]={'a',';',0,0,'b',0,0,0};
static const uint8_t binary[]={0xde,0xad,0xbe,0xef};
static const uint64_t qword=0x1122334455667788ULL;
static const uint16_t edited_text[]={
	'l','i','n','e',' ','o','n','e','\n','l','i','n','e',' ','t','w','o',0,
};
static const uint8_t edited_binary[]={1,2,0xff};
static const uint16_t edited_multi[]={'o','n','e',0,0,'t','w','o',0,0};

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int prepare_hive(void){
	regedit_hive hive;
	uint32_t number=42;
	int result=-1,ready;
	memset(long_name,'n',sizeof(long_name)-1);
	for(size_t index=0;index<40;index++)
		strcat(deep_path,index?"\\abcdefghijklmnopqrstuvwxyz012345":"abcdefghijklmnopqrstuvwxyz012345");
	if(gui_test_make_hive(TEST_HIVE)<0||regedit_open(&hive,TEST_HIVE,false)<0)
		return -1;
	for(size_t index=0;index<140;index++){
		char key[40];
		snprintf(key,sizeof(key),"Wide\\Key%03zu",index);
		if(regedit_mkdir(&hive,key)<0){regedit_close(&hive);return -1;}
	}
	ready=regedit_mkdir(&hive,"Branch\\Child")==0&&regedit_mkdir(&hive,deep_path)==0&&
		regedit_mkdir(&hive,"Foo\\Nested\\Child")==0&&
		regedit_set_text(&hive,"Foo\\Nested","Content",hive_t_REG_SZ,"before")==0&&
		regedit_set_text(&hive,"Foo\\Nested","String",hive_t_REG_SZ,"edit me")==0&&
		regedit_set_value(&hive,"Foo\\Nested","Bytes",hive_t_REG_BINARY,
			binary,sizeof(binary))==0&&
		regedit_set_value(&hive,"Foo\\Nested","Dword",hive_t_REG_DWORD,
			&number,sizeof(number))==0&&
		regedit_set_value(&hive,"Foo\\Nested","MultiString",hive_t_REG_MULTI_SZ,
			multi,sizeof(multi))==0&&
		regedit_set_text(&hive,"Foo\\Nested","Big",hive_t_REG_QWORD,
			"0x1122334455667788")==0&&
		regedit_set_text(&hive,"Foo\\Nested","CaseOnly",hive_t_REG_SZ,
			"case")==0&&
		regedit_set_text(&hive,"Foo\\Nested","CollideA",hive_t_REG_SZ,
			"a")==0&&
		regedit_set_text(&hive,"Foo\\Nested","CollideB",hive_t_REG_SZ,
			"b")==0&&
		regedit_set_text(&hive,"Foo\\Nested","EmptyRename",hive_t_REG_SZ,
			"empty")==0&&
		regedit_set_text(&hive,"Foo\\Nested","Rollback",hive_t_REG_SZ,
			"original")==0&&
		regedit_set_text(&hive,"Foo\\Nested","",hive_t_REG_SZ,
			"default")==0&&
		regedit_set_text(&hive,"",long_name,hive_t_REG_SZ,"long name")==0&&
		regedit_set_value(&hive,"","Multi",hive_t_REG_MULTI_SZ,multi,sizeof(multi))==0&&
		regedit_set_text(&hive,"","Default",hive_t_REG_SZ,"hello")==0&&
		regedit_set_value(&hive,"","Number",hive_t_REG_DWORD,&number,sizeof(number))==0&&
		regedit_mkdir(&hive,"Scale")==0;
	for(size_t index=0;ready&&index<512;index++){
		char name[40];
		uint32_t value=(uint32_t)index;
		snprintf(name,sizeof(name),"Value%03zu",index);
		if(regedit_set_value(&hive,"Scale",name,hive_t_REG_DWORD,
			&value,sizeof(value))<0)ready=0;
	}
	if(ready&&regedit_commit(&hive)==0)result=0;
	regedit_close(&hive);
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

static lv_obj_t*value_row(size_t index){
	for(int32_t i=0;i<lv_obj_get_child_count(app.value_list);i++){
		lv_obj_t*row=lv_obj_get_child(app.value_list,i);
		size_t current;
		uint64_t key;
		if(aux_m3_recycler_item(row,&current,&key,NULL)==0&&current==index&&
			index<app.value_count&&app.values[index].key==key)return row;
	}
	return NULL;
}

static int value_index(const char*name){
	for(size_t index=0;index<app.value_count;index++)
		if(!strcmp(app.values[index].name,name))return (int)index;
	return -1;
}

static bool open_value(aux_lv_window*window,const char*name){
	int index=value_index(name);
	if(index<0)return false;
	app.selected_value=(size_t)index;
	return activate(window,"Edit value");
}

static bool click_value(aux_lv_window*window,const char*name){
	int index=value_index(name);
	lv_obj_t*row=index<0?NULL:value_row((size_t)index);
	if(!row)return false;
	lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
	return aux_lv_window_poll(window,250)==0;
}

static bool value_exact_name(const char*name){
	hive_node_h node=regedit_node(&app.hive,"Foo\\Nested",false);
	hive_value_h*values;
	bool found=false;
	if(!node||!(values=hivex_node_values(app.hive.hive,node)))return false;
	for(size_t index=0;values[index];index++){
		char*key=hivex_value_key(app.hive.hive,values[index]);
		if(key&&!strcmp(key,name))found=true;
		free(key);
	}
	free(values);
	return found;
}

static bool utf16_is(const regedit_data*data,const char*text){
	const uint8_t*bytes=data->data;
	size_t length=strlen(text);
	if(data->type!=hive_t_REG_SZ||data->length!=(length+1)*2)return false;
	for(size_t index=0;index<length;index++)
		if(bytes[index*2]!=(uint8_t)text[index]||bytes[index*2+1])return false;
	return !bytes[length*2]&&!bytes[length*2+1];
}

static bool value_text_is(const char*name,const char*text){
	regedit_data data={0};
	bool result=regedit_get_value(&app.hive,"Foo\\Nested",name,&data)==0&&
		utf16_is(&data,text);
	regedit_data_free(&data);
	return result;
}

static lv_obj_t*find_dropdown(lv_obj_t*parent){
	if(lv_obj_check_type(parent,&lv_dropdown_class))return parent;
	for(int32_t index=0;index<lv_obj_get_child_count(parent);index++){
		lv_obj_t*found=find_dropdown(lv_obj_get_child(parent,index));
		if(found)return found;
	}
	return NULL;
}

static void flush_window(aux_lv_window*window){
	check(aux_lv_window_poll(window,250)==0,"window changes finish rendering");
	aux_lv_tick(33);
	aux_lv_timer_handler();
}

static void cancel_dialog(aux_lv_window*window){
	if(app.dialog)(void)aux_lv_dialog_complete(app.dialog,AUX_LV_DIALOG_CANCEL);
	check(aux_lv_window_poll(window,250)==0&&!app.dialog,"cancel the value dialog");
}

static void save_dialog(aux_lv_window*window){
	lv_obj_t*content=aux_lv_dialog_content(app.dialog);
	lv_obj_t*panel=content?lv_obj_get_parent(content):NULL;
	lv_obj_t*footer=panel?lv_obj_get_child(panel,-1):NULL;
	lv_obj_t*button=footer?lv_obj_get_child(footer,-1):NULL;
	if(button)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	if(app.input)lv_obj_send_event(app.input,LV_EVENT_READY,NULL);
	check(aux_lv_window_poll(window,250)==0,"dialog changes finish rendering");
}

static void rebuild_nested(aux_lv_window*window,lv_obj_t*screen){
	free(app.selected),app.selected=strdup("\\Foo\\Nested"),app.child_page=0;
	registry_editor_build(screen,&app);
	flush_window(window);
}

static void test_edit_value_flow(aux_lv_window*window,lv_obj_t*screen){
	regedit_data value={0};
	rebuild_nested(window,screen);
	check(value_index("String")>=0&&value_index("Dword")>=0&&
		value_index("Bytes")>=0&&value_index("Big")>=0&&
		value_index("MultiString")>=0,
		"the nested key exposes every value type to the editor");

	check(click_value(window,"String"),"click a string value");
	check(app.dialog&&app.dialog_kind==REGISTRY_DIALOG_EDIT_VALUE&&
		app.input&&app.second_input,
		"the edit-value flow separates the value name and string editor");
	if(app.dialog&&app.input&&app.second_input){
		check(!strcmp(lv_textarea_get_text(app.input),"String"),
			"the edit-value flow keeps the value name");
		check(!strcmp(lv_textarea_get_text(app.second_input),"edit me"),
			"the string editor shows the current value");
		check(!lv_textarea_get_one_line(app.second_input),
			"string values use a multi-line editor");
		lv_textarea_set_text(app.input,"Renamed");
		lv_textarea_set_text(app.second_input,"line one\nline two");
		save_dialog(window);
		check(regedit_get_value(&app.hive,"Foo\\Nested","String",&value)<0&&
			errno==ENOENT,"renaming a value removes the old name");
		check(regedit_get_value(&app.hive,"Foo\\Nested","Renamed",&value)==0&&
			value.type==hive_t_REG_SZ&&value.length==sizeof(edited_text)&&
			!memcmp(value.data,edited_text,sizeof(edited_text)),
			"the string editor saves multiline text under the new name");
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(click_value(window,"Dword"),"click a DWORD value");
	if(app.dialog&&app.input&&app.second_input){
		check(!strcmp(lv_textarea_get_text(app.input),"Dword"),
			"the DWORD editor keeps the value name");
		check(!strcmp(lv_textarea_get_text(app.second_input),"42"),
			"the DWORD editor starts in decimal");
		check(lv_textarea_get_one_line(app.second_input),
			"numeric values use a one-line editor");
		lv_obj_t*dropdown=find_dropdown(aux_lv_dialog_content(app.dialog));
		check(dropdown!=NULL,"numeric values expose a number base selector");
		if(dropdown){
			lv_dropdown_set_selected(dropdown,2);
			lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
			check(!strcmp(lv_textarea_get_text(app.second_input),"0x0000002a"),
				"the hexadecimal base reformats the DWORD");
			lv_dropdown_set_selected(dropdown,0);
			lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
			check(!strcmp(lv_textarea_get_text(app.second_input),"52"),
				"the octal base reformats the DWORD");
			lv_dropdown_set_selected(dropdown,1);
			lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
			check(!strcmp(lv_textarea_get_text(app.second_input),"42"),
				"the decimal base restores the DWORD");
		}
		lv_textarea_set_text(app.second_input,"1000");
		save_dialog(window);
		uint32_t number=0;
		check(regedit_get_value(&app.hive,"Foo\\Nested","Dword",&value)==0&&
			value.type==hive_t_REG_DWORD&&value.length==sizeof(number)&&
			(memcpy(&number,value.data,sizeof(number)),number==1000),
			"the DWORD editor saves the selected base");
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(click_value(window,"MultiString"),"click a multi-string value");
	if(app.dialog&&app.input&&app.second_input){
		check(!strcmp(lv_textarea_get_text(app.input),"MultiString"),
			"the multi-string editor keeps the value name");
		check(!strcmp(lv_textarea_get_text(app.second_input),"a;\n\nb\n"),
			"the multi-string editor shows one string per line");
		check(!lv_textarea_get_one_line(app.second_input),
			"multi-string values use a multi-line editor");
		save_dialog(window);
		check(regedit_get_value(&app.hive,"Foo\\Nested","MultiString",&value)==0&&
			value.length==sizeof(multi)&&!memcmp(value.data,multi,sizeof(multi)),
			"unchanged multi-string save preserves empty entries and semicolons");
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(click_value(window,"MultiString"),"click the multi-string value again");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.second_input,"one\n\ntwo");
		save_dialog(window);
		check(regedit_get_value(&app.hive,"Foo\\Nested","MultiString",&value)==0,
			"the multi-string editor saves empty entries");
		if(value.data){
			char*text=regedit_multi_text(value.data,value.length);
			check(text&&!strcmp(text,"\"one\"\n\"\"\n\"two\"\n"),
				"the multi-string editor writes empty entries");
			free(text);
		}
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(click_value(window,"Bytes"),"click a binary value");
	if(app.dialog&&app.input&&app.second_input){
		check(!strcmp(lv_textarea_get_text(app.input),"Bytes"),
			"the binary editor keeps the value name");
		check(!strcmp(lv_textarea_get_text(app.second_input),"de ad be ef"),
			"the binary editor shows hexadecimal bytes");
		check(!lv_textarea_get_one_line(app.second_input),
			"binary values use a multi-line editor");
		lv_textarea_set_text(app.second_input,"01 02 ff");
		save_dialog(window);
		check(regedit_get_value(&app.hive,"Foo\\Nested","Bytes",&value)==0&&
			value.type==hive_t_REG_BINARY&&value.length==sizeof(edited_binary)&&
			!memcmp(value.data,edited_binary,sizeof(edited_binary)),
			"the binary editor saves hexadecimal bytes");
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(click_value(window,"Big"),"click a QWORD value");
	if(app.dialog&&app.input&&app.second_input){
		check(!strcmp(lv_textarea_get_text(app.input),"Big"),
			"the QWORD editor keeps the value name");
		check(!strcmp(lv_textarea_get_text(app.second_input),
			"1234605616436508552"),"the QWORD editor starts in decimal");
		lv_obj_t*dropdown=find_dropdown(aux_lv_dialog_content(app.dialog));
		check(dropdown!=NULL,"QWORD values expose a number base selector");
		if(dropdown){
			lv_dropdown_set_selected(dropdown,2);
			lv_obj_send_event(dropdown,LV_EVENT_VALUE_CHANGED,NULL);
			check(!strcmp(lv_textarea_get_text(app.second_input),
				"0x1122334455667788"),"the hexadecimal base reformats the QWORD");
		}
		save_dialog(window);
		uint64_t number=0;
		check(regedit_get_value(&app.hive,"Foo\\Nested","Big",&value)==0&&
			value.type==hive_t_REG_QWORD&&value.length==sizeof(number)&&
			(memcpy(&number,value.data,sizeof(number)),number==qword),
			"the QWORD editor saves the selected base");
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	app.selected_value=(size_t)value_index("Renamed");
	check(activate(window,"Edit value"),
		"the toolbar edit action opens the value dialog");
	check(app.dialog&&app.dialog_kind==REGISTRY_DIALOG_EDIT_VALUE,
		"the toolbar edit action uses the edit-value flow");
	if(app.dialog)cancel_dialog(window);

	free(app.selected),app.selected=strdup("\\"),app.child_page=0;
	registry_editor_build(screen,&app);
	flush_window(window);
}

static void test_rename_rules(aux_lv_window*window,lv_obj_t*screen){
	rebuild_nested(window,screen);
	check(open_value(window,"CaseOnly"),"open the case-only rename value");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"caseonly");
		save_dialog(window);
		check(value_exact_name("caseonly")&&!value_exact_name("CaseOnly")&&
			value_text_is("caseonly","case"),
			"a case-only rename updates the stored name without deleting the value");
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(open_value(window,"CollideA"),"open the value for a rename collision");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"CollideB");
		save_dialog(window);
		check(app.dialog&&app.status[0],
			"a rename collision keeps the dialog open and reports the conflict");
		check(value_exact_name("CollideA")&&value_exact_name("CollideB")&&
			value_text_is("CollideA","a")&&value_text_is("CollideB","b"),
			"a rename collision leaves both values unchanged");
		cancel_dialog(window);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(open_value(window,"EmptyRename"),"open the value for a default-name collision");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"");
		save_dialog(window);
		check(app.dialog&&app.status[0],
			"renaming onto the default value reports a conflict");
		check(value_exact_name("")&&value_exact_name("EmptyRename")&&
			value_text_is("","default")&&value_text_is("EmptyRename","empty"),
			"renaming onto the default value leaves both values unchanged");
		cancel_dialog(window);
	}else if(app.dialog)cancel_dialog(window);
}

static void test_edit_rollback(aux_lv_window*window,lv_obj_t*screen){
	regedit_data value={0};
	uint32_t number=0;
	rebuild_nested(window,screen);
	check(open_value(window,"Rollback"),"open the value for commit rollback");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"RollbackFailed");
		lv_textarea_set_text(app.second_input,"failed");
		app.hive.failed=true;
		save_dialog(window);
		check(app.dialog&&app.status[0],
			"a failed commit keeps the edit dialog open");
		check(!app.hive.dirty,"a failed commit leaves the model clean");
		check(!value_exact_name("RollbackFailed")&&
			value_text_is("Rollback","original"),
			"a failed commit does not mutate the model");
		app.hive.failed=false;
		cancel_dialog(window);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(open_value(window,"Dword"),"open a value for a later commit");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.second_input,"1001");
		save_dialog(window);
		check(regedit_get_value(&app.hive,"Foo\\Nested","Dword",&value)==0&&
			value.type==hive_t_REG_DWORD&&value.length==sizeof(number)&&
			(memcpy(&number,value.data,sizeof(number)),number==1001)&&
			!value_exact_name("RollbackFailed")&&
			value_text_is("Rollback","original"),
			"a later commit never writes the failed edit");
		regedit_data_free(&value);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(open_value(window,"Rollback"),"open the value for write rollback");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"RollbackWriteFailed");
		lv_textarea_set_text(app.second_input,"write-failed");
		app.hive.recovery=true;
		save_dialog(window);
		check(app.dialog&&app.status[0],
			"a failed write keeps the edit dialog open");
		check(!app.hive.dirty&&!value_exact_name("RollbackWriteFailed")&&
			value_text_is("Rollback","original"),
			"a failed write does not mutate the model");
		app.hive.recovery=false;
		cancel_dialog(window);
	}else if(app.dialog)cancel_dialog(window);

	rebuild_nested(window,screen);
	check(open_value(window,"Rollback"),"open the value for cancel rollback");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"CanceledRename");
		lv_textarea_set_text(app.second_input,"canceled");
		cancel_dialog(window);
		check(!app.hive.dirty&&!value_exact_name("CanceledRename")&&
			value_text_is("Rollback","original"),
			"cancel leaves the model unchanged");
	}else if(app.dialog)cancel_dialog(window);
}

static void test_dialog_reentry(aux_lv_window*window,lv_obj_t*screen){
	regedit_data value={0};
	uint32_t number=0;
	rebuild_nested(window,screen);
	check(open_value(window,"Rollback"),"open the first value dialog");
	aux_lv_dialog*first=app.dialog;
	check(first!=NULL,"the first value dialog opens");
	if(!first)return;
	check(app.edit_button&&lv_obj_has_state(app.edit_button,LV_STATE_DISABLED),
		"the edit action is disabled while a dialog is open");
	(void)activate(window,"Edit value");
	check(app.dialog==first,"the edit action cannot open a second dialog");
	if(value_row(0))lv_obj_send_event(value_row(0),LV_EVENT_CLICKED,NULL);
	check(aux_lv_window_poll(window,250)==0,
		"click another value while the dialog is open");
	check(app.dialog==first,"a value click cannot replace the open dialog");
	if(app.dialog==first){
		cancel_dialog(window);
		check(app.dialog==NULL&&app.input==NULL&&app.second_input==NULL&&
			app.edit_name==NULL&&app.edit_button&&
			!lv_obj_has_state(app.edit_button,LV_STATE_DISABLED),
			"closing the dialog clears only its own handles");
		rebuild_nested(window,screen);
		check(open_value(window,"Dword"),"reopen a value dialog after reentry");
		if(app.dialog&&app.input&&app.second_input){
			lv_textarea_set_text(app.second_input,"1002");
			save_dialog(window);
			check(regedit_get_value(&app.hive,"Foo\\Nested","Dword",&value)==0&&
				value.type==hive_t_REG_DWORD&&value.length==sizeof(number)&&
				(memcpy(&number,value.data,sizeof(number)),number==1002),
				"a dialog opened after reentry saves normally");
			regedit_data_free(&value);
		}else if(app.dialog)cancel_dialog(window);
	}else{
		if(app.dialog&&app.dialog!=first)aux_lv_dialog_close(app.dialog);
		aux_lv_dialog_close(first);
		app.dialog=NULL,app.input=app.second_input=app.edit_base=NULL;
		free(app.edit_name),app.edit_name=NULL;
		app.dialog_kind=REGISTRY_DIALOG_NONE;
		(void)aux_lv_window_poll(window,250);
	}
}

static void test_window(void){
	struct aux_lv_window_create options={
		.width=820,
		.height=560,
		.title="Registry Editor",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	window_fake_init(&window_mock,1024,768);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a registry editor window");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	window_mock.accessibility_client=aux_lv_window_client(window)->id;
	window_mock.restrict_accessibility_client=true;
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	check(registry_editor_init(&app,NULL)==0&&!app.open,"desktop launch starts without a hive");
	registry_editor_build(screen,&app);
	check(app.tree&&app.key_count==0,"empty editor still builds the Open flow");
	check(aux_lv_window_poll(window,250)==0&&activate(window,"New key")&&!app.dialog,
		"editing actions stay disabled until a hive opens");
	check(activate(window,"Open"),"empty editor opens its file dialog");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,TEST_HIVE);
		save_dialog(window);
	}
	check(app.open,"Open dialog loads a registry hive");
	check(registry_editor_open(&app,"/missing/registry.hive")<0&&app.open&&
		regedit_node(&app.hive,"Branch\\Child",false),"failed Open preserves the previous hive and model");
	registry_editor_build(screen,&app);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&aux_lv_window_poll(window,0)==0,
		"the registry editor window presents");
	check(app.key_count>=2&&app.value_count>=2&&
		aux_m3_recycler_holder_count(app.tree_recycler)<=128&&
		aux_m3_recycler_holder_count(app.value_recycler)<=128&&value_row(0),
		"the key tree and value list show the hive");
	if(app.tree&&lv_obj_get_child_count(app.tree)>0){
		lv_obj_t*row=lv_obj_get_child(app.tree,0);
		lv_obj_send_event(row,LV_EVENT_PRESSED,NULL);
		lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
		registry_editor_build(screen,&app);
		(void)lv_timer_handler();
		check(app.tree&&app.tree_recycler&&!app.pending&&!app.lists_pending,
			"rebuilding immediately after a queued registry selection cancels stale callbacks");
	}
	if(value_row(0)){
		lv_obj_t*row=value_row(0);
		lv_obj_send_event(row,LV_EVENT_PRESSED,NULL);
		(void)aux_m3_recycler_invalidate(app.value_recycler);
		lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
		check(!app.dialog&&!app.value_press_holder,
			"a release after value rebind is rejected and consumes its stale press");
	}
	check(find_button("Import registry file")&&find_button("Export registry file")&&
		find_button("New key")&&find_button("New value")&&
		find_button("Edit value")&&find_button("Delete key")&&
		find_button("Delete selected value"),
		"the toolbar actions have accessibility names");
	test_edit_value_flow(window,screen);
	test_dialog_reentry(window,screen);
	test_rename_rules(window,screen);
	test_edit_rollback(window,screen);
	if(app.key_count>2){
		lv_obj_t*target=lv_obj_get_child(app.tree,2);
		char*expected=strdup(app.keys[2].path);
		lv_obj_t*extra=lv_obj_create(app.tree);
		lv_obj_move_to_index(extra,0);
		lv_obj_send_event(target,LV_EVENT_PRESSED,NULL);
		lv_obj_send_event(target,LV_EVENT_CLICKED,NULL);
		check(expected&&app.selected&&!strcmp(app.selected,expected)&&
			!strcmp(app.keys[2].path,expected),
			"key rows keep their logical index when siblings are reordered");
		free(expected);
		lv_obj_delete(extra);
	}
	check(activate(window,"New key"),"activate the new key action");
	check(app.dialog&&app.dialog_kind==REGISTRY_DIALOG_NEW_KEY,
		"the new key action opens its dialog");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"New\\Tree");
		save_dialog(window);
		aux_lv_tick(33);
		aux_lv_timer_handler();
		check(regedit_node(&app.hive,"New\\Tree",false)!=0,
			"the dialog creates and commits a key");
	}
	free(app.selected),app.selected=strdup("\\Scale"),app.child_page=0;
	registry_editor_build(screen,&app);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	{
		int32_t stride=aux_m3_dp(72)+lv_obj_get_style_pad_row(app.value_list,0);
		int32_t content=512*aux_m3_dp(72)+511*lv_obj_get_style_pad_row(
			app.value_list,0);
		check(app.value_count==512&&lv_obj_get_child_count(app.value_list)<app.value_count&&
			value_row(0)&&!value_row(511),
			"a long value list materializes only the rows around the viewport");
		lv_obj_scroll_to_y(app.value_list,stride*400,LV_ANIM_OFF);
		lv_obj_update_layout(app.value_list);
		lv_obj_t*row=value_row(400);
		check(row&&lv_obj_get_y(row)==stride*400&&
			lv_obj_get_y(row)+aux_m3_dp(72)>lv_obj_get_scroll_y(app.value_list)&&
			lv_obj_get_y(row)<lv_obj_get_scroll_y(app.value_list)+
				lv_obj_get_content_height(app.value_list)&&!value_row(0),
			"scrolling maps a later value to its logical row and recycles the first");
		lv_obj_scroll_to_y(app.value_list,INT32_MAX,LV_ANIM_OFF);
		lv_obj_update_layout(app.value_list);
		check(value_row(511)&&lv_obj_get_y(value_row(511))==stride*511&&
			lv_obj_get_scroll_y(app.value_list)+
				lv_obj_get_scroll_bottom(app.value_list)==
				content-lv_obj_get_content_height(app.value_list),
			"the last value is reachable and the long list keeps its scroll range");
		lv_obj_scroll_to_y(app.value_list,0,LV_ANIM_OFF);
		lv_obj_update_layout(app.value_list);
		check(value_row(0)&&!value_row(511),
			"scrolling back restores the first value row");
		check(aux_m3_recycler_holder_count(app.value_recycler)<=128&&value_row(0)&&
			lv_obj_get_scroll_bottom(app.value_list)==content-lv_obj_get_content_height(app.value_list),
			"the value recycler keeps a bounded holder pool and its scroll range");
		{
			char*selected=app.selected;
			size_t keys=app.key_count,values=app.value_count;
			app.selected=strdup("\\Missing\\Key");
			check(app.selected&&registry_editor_reload(&app)<0&&
				app.key_count==keys&&app.value_count==values&&value_row(0)&&
				app.status[0],
				"a failed reload preserves the previous keys and values");
			free(app.selected),app.selected=selected,app.status[0]=0;
		}
	}
	lv_obj_scroll_to_y(app.value_list,INT32_MAX,LV_ANIM_OFF);
	{
		char*scale=app.selected;
		app.selected=strdup("\\");
		check(app.selected&&registry_editor_reload(&app)==0&&
			lv_obj_get_scroll_y(app.value_list)==0&&value_row(0),
			"replacing a long value list resets its clamped scroll position");
		free(scale);
	}
	registry_editor_build(screen,&app);
	for(size_t index=0;index<app.value_count;index++){
		if(strcmp(app.values[index].name,long_name)&&strcmp(app.values[index].name,"Multi"))continue;
		bool is_multi=!strcmp(app.values[index].name,"Multi");
		(void)aux_m3_recycler_scroll_to_key(app.value_recycler,app.values[index].key,0);
		lv_obj_update_layout(app.value_list);
		lv_obj_t*item=value_row(index);
		if(!item){
			check(false,"value key scroll materializes the requested row");
			continue;
		}
			lv_obj_send_event(item,LV_EVENT_PRESSED,NULL);
			lv_obj_send_event(item,LV_EVENT_CLICKED,NULL);
		check(app.dialog&&app.edit_name&&(!is_multi?strlen(app.edit_name)==399:true),
			"editor retains the complete value name");
		if(app.dialog){
			if(!is_multi)(void)aux_lv_dialog_complete(app.dialog,AUX_LV_DIALOG_CANCEL);
			else save_dialog(window);
			if(is_multi){
				regedit_data value={0};
				check(regedit_get_value(&app.hive,"","Multi",&value)==0&&
					value.length==sizeof(multi)&&!memcmp(value.data,multi,sizeof(multi)),
					"unchanged GUI save preserves empty multi-string items and semicolons");
				regedit_data_free(&value);
			}else{
				regedit_data value={0};
				check(regedit_get_value(&app.hive,"",long_name,&value)==0,
					"saving a long value name updates the original value");
				regedit_data_free(&value);
			}
		}
	}
	free(app.selected),app.selected=strdup(deep_path);
	registry_editor_build(screen,&app);
	check(app.selected&&strlen(app.selected)>1024&&app.key_count==41,
		"tree navigation retains full paths past depth 32 and 1024 bytes");
	free(app.selected),app.selected=strdup("\\Wide"),app.child_page=0;
	registry_editor_build(screen,&app);
	check(app.child_count==140&&app.key_count==130,"large subkey lists load a bounded visible page");
	check(aux_lv_window_poll(window,250)==0&&activate(window,"Next keys"),"navigate to the next subkey page");
	check(aux_lv_window_poll(window,250)==0&&app.child_page==128&&app.key_count==14,
		"pagination exposes the final children without silently hiding keys");
	free(app.selected),app.selected=strdup("\\Foo\\Nested"),app.child_page=0;
	registry_editor_build(screen,&app);
	check(activate(window,"Export registry file"),"export a selected non-root key");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,TEST_REG);
		lv_textarea_set_text(app.second_input,"HKEY_LOCAL_MACHINE\\SOFTWARE");
		save_dialog(window);
	}
	check(activate(window,"Import registry file"),"import while the exported child remains selected");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,TEST_REG);
		lv_textarea_set_text(app.second_input,"HKEY_LOCAL_MACHINE\\SOFTWARE");
		save_dialog(window);
	}
	check(regedit_node(&app.hive,"Foo\\Nested\\Child",false)&&
		!regedit_node(&app.hive,"Foo\\Nested\\Foo",false),
		"prefixed GUI import maps to the hive root without duplicating the selected path");
	{
		regedit_data data={0};
		uint32_t number=0;
		uint64_t big=0;
		check(regedit_get_value(&app.hive,"Foo\\Nested","Renamed",&data)==0&&
			data.type==hive_t_REG_SZ&&data.length==sizeof(edited_text)&&
			!memcmp(data.data,edited_text,sizeof(edited_text)),
			".reg round trip preserves the multiline string value");
		regedit_data_free(&data);
		check(regedit_get_value(&app.hive,"Foo\\Nested","Dword",&data)==0&&
			data.type==hive_t_REG_DWORD&&data.length==sizeof(number)&&
			(memcpy(&number,data.data,sizeof(number)),number==1001),
			".reg round trip preserves the edited DWORD value");
		regedit_data_free(&data);
		check(regedit_get_value(&app.hive,"Foo\\Nested","Bytes",&data)==0&&
			data.type==hive_t_REG_BINARY&&data.length==sizeof(edited_binary)&&
			!memcmp(data.data,edited_binary,sizeof(edited_binary)),
			".reg round trip preserves the edited binary value");
		regedit_data_free(&data);
		check(regedit_get_value(&app.hive,"Foo\\Nested","Big",&data)==0&&
			data.type==hive_t_REG_QWORD&&data.length==sizeof(big)&&
			(memcpy(&big,data.data,sizeof(big)),big==qword),
			".reg round trip preserves the edited QWORD value");
		regedit_data_free(&data);
		check(regedit_get_value(&app.hive,"Foo\\Nested","MultiString",&data)==0&&
			data.length==sizeof(edited_multi)&&
			!memcmp(data.data,edited_multi,sizeof(edited_multi)),
			".reg round trip preserves the edited multi-string value");
		regedit_data_free(&data);
	}
	FILE*input=fopen(TEST_REG,"wb");
	check(input!=NULL,"prepare a failed GUI import");
	if(input){
		fputs("Windows Registry Editor Version 5.00\n"
			"[HKEY_LOCAL_MACHINE\\SOFTWARE\\Foo\\Nested]\n\"Content\"=\"partial\"\n"
			"[-HKEY_LOCAL_MACHINE\\SOFTWARE\\Foo\\Nested\\Child]\n"
			"[HKEY_LOCAL_MACHINE\\SOFTWARE\\Foo\\Nested]\n\"Bad\"=\"text\"garbage\n",input);
		fclose(input);
	}
	check(activate(window,"Import registry file"),"activate the invalid GUI import");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,TEST_REG);
		lv_textarea_set_text(app.second_input,"HKEY_LOCAL_MACHINE\\SOFTWARE");
		save_dialog(window);
	}
	check(app.status[0]&&!app.hive.dirty,"failed import reports an error and leaves a clean model");
	check(app.dialog&&aux_lv_dialog_complete(app.dialog,AUX_LV_DIALOG_CANCEL)==0&&
		aux_lv_window_poll(window,250)==0&&!app.dialog,
		"cancel the failed import before using its modal parent");
	check(activate(window,"New value"),"perform a successful edit after failed import");
	if(app.dialog&&app.input&&app.second_input){
		lv_textarea_set_text(app.input,"Unrelated");
		lv_textarea_set_text(app.second_input,"saved");
		save_dialog(window);
	}
	regedit_hive reopened;
	regedit_data value={0};
	static const uint16_t before[]={'b','e','f','o','r','e',0};
	check(regedit_open(&reopened,TEST_HIVE,false)==0,"reopen after the later GUI save");
	check(regedit_get_value(&reopened,"Foo\\Nested","Content",&value)==0&&
		value.length==sizeof(before)&&!memcmp(value.data,before,sizeof(before))&&
		regedit_node(&reopened,"Foo\\Nested\\Child",false),
		"the later GUI save never commits failed-import updates or deletions");
	regedit_data_free(&value);
	check(regedit_get_value(&reopened,"Foo\\Nested","Unrelated",&value)==0,
		"the unrelated GUI edit is committed");
	regedit_data_free(&value),regedit_close(&reopened);
	check(activate(window,"New key"),"open a form before cancel-versus-ready");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"CanceledForm");
		(void)aux_lv_dialog_complete(app.dialog,AUX_LV_DIALOG_CANCEL);
		lv_obj_send_event(app.input,LV_EVENT_READY,NULL);
		check(aux_lv_window_poll(window,250)==0&&!app.dialog&&
			!regedit_node(&app.hive,"CanceledForm",false),
			"queued cancel wins over ready without mutating the hive");
	}
	check(activate(window,"New key"),"open a form before owner teardown");
	if(app.dialog&&app.input){
		lv_textarea_set_text(app.input,"DestroyedForm");
		lv_obj_send_event(app.input,LV_EVENT_READY,NULL);
	}
	{
		bool queued=false;
		if(app.tree&&lv_obj_get_child_count(app.tree)>0){
			lv_obj_t*row=lv_obj_get_child(app.tree,0);
			lv_obj_send_event(row,LV_EVENT_PRESSED,NULL);
			lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
			queued=app.pending||app.lists_pending;
		}
		registry_editor_destroy(&app);
		(void)lv_timer_handler();
		check(queued&&!app.pending&&!app.lists_pending&&!app.screen,
			"destroy cancels queued registry callbacks before their owner disappears");
	}
	aux_lv_window_destroy(window);
	(void)lv_timer_handler();
	check(!app.dialog&&!app.input&&!app.second_input&&
		!regedit_node(&app.hive,"DestroyedForm",false),
		"owner teardown cancels submission and clears form handles");
	window_fake_fini(&window_mock);
}

/* Each value must be refused as text or come back byte for byte. */
static void test_value_bytes(
	regedit_hive*hive,const char*name,hive_type type,
	const void*data,size_t length,bool editable
){
	regedit_data after={0};
	check(regedit_set_value(hive,"",name,type,data,length)==0&&
		regedit_commit(hive)==0,name);
	check(registry_value_editable(TEST_HIVE,"",name,
		REGISTRY_BASE_DECIMAL)==editable,name);
	check(registry_value_store(hive,"",name,"Moved",type,
		REGISTRY_BASE_DECIMAL,NULL)==0&&
		regedit_get_value(hive,"","Moved",&after)==0&&after.type==type&&
		after.length==length&&(!length||!memcmp(after.data,data,length)),name);
	regedit_data_free(&after);
	check(registry_value_store(hive,"","Moved",name,type,
		REGISTRY_BASE_DECIMAL,NULL)==0,name);
}

/* A summary never ends inside a character, wherever a 4 byte one is cut. */
static void test_summary_cut(regedit_hive*hive){
	char text[200],summary[192];
	for(size_t lead=187;lead<=190;lead++){
		char name[16];
		hive_node_h node;
		hive_value_h value=0;
		size_t expected=lead==187?lead+4:lead;
		memset(text,'a',lead);
		strcpy(text+lead,"\xf0\x9f\x98\x80z");
		snprintf(name,sizeof(name),"Cut%zu",lead);
		if(!registry_value_store(hive,"",NULL,name,hive_t_REG_SZ,
				REGISTRY_BASE_DECIMAL,text)&&
			(node=regedit_node(hive,"",false)))
			value=hivex_node_get_value(hive->hive,node,name);
		registry_value_summary(hive->hive,value,hive_t_REG_SZ,summary,sizeof(summary));
		check(value&&strlen(summary)==expected&&!memcmp(summary,text,expected),name);
	}
}

static void test_value_codec(void){
	static const uint8_t text[]={'a',0,0,0},nul[]={'a',0,0,0,'b',0,0,0};
	static const uint8_t open_text[]={'a',0},odd[]={'a',0,0};
	static const uint8_t leading[]={0,0,'b',0,0,0,0,0},alone[]={0,0,0,0};
	static const uint8_t number[]={1,2,3,4},wide[]={1,2,3,4,5,6,7,8};
	static const uint8_t bytes[]={0,0xff,0,1};
	regedit_hive hive;
	regedit_data value={0};
	if(gui_test_make_hive(TEST_HIVE)<0||regedit_open(&hive,TEST_HIVE,false)<0){
		check(false,"make the value fixture");
		return;
	}
	test_value_bytes(&hive,"Sz",hive_t_REG_SZ,text,sizeof(text),true);
	test_value_bytes(&hive,"SzNul",hive_t_REG_SZ,nul,sizeof(nul),false);
	test_value_bytes(&hive,"SzOpen",hive_t_REG_SZ,open_text,sizeof(open_text),false);
	test_value_bytes(&hive,"SzOdd",hive_t_REG_SZ,odd,sizeof(odd),false);
	test_value_bytes(&hive,"Expand",hive_t_REG_EXPAND_SZ,text,sizeof(text),true);
	test_value_bytes(&hive,"Link",hive_t_REG_LINK,text,sizeof(text),true);
	test_value_bytes(&hive,"Leading",hive_t_REG_MULTI_SZ,leading,sizeof(leading),true);
	test_value_bytes(&hive,"Alone",hive_t_REG_MULTI_SZ,alone,sizeof(alone),false);
	test_value_bytes(&hive,"Dword",hive_t_REG_DWORD,number,sizeof(number),true);
	test_value_bytes(&hive,"Short",hive_t_REG_DWORD,number,2,false);
	test_value_bytes(&hive,"Big",hive_t_REG_DWORD_BIG_ENDIAN,number,sizeof(number),true);
	test_value_bytes(&hive,"Qword",hive_t_REG_QWORD,wide,sizeof(wide),true);
	test_value_bytes(&hive,"Binary",hive_t_REG_BINARY,bytes,sizeof(bytes),true);
	test_value_bytes(&hive,"Empty",hive_t_REG_BINARY,bytes,0,true);
	test_value_bytes(&hive,"None",hive_t_REG_NONE,bytes,sizeof(bytes),true);
	test_value_bytes(&hive,"Custom",(hive_type)0x1234,bytes,sizeof(bytes),true);
	check(registry_value_store(&hive,"","Sz","Sz",hive_t_REG_SZ,
		REGISTRY_BASE_DECIMAL,NULL)==0&&!hive.dirty,
		"the same name writes nothing");
	check(registry_value_store(&hive,"","Sz","Sz",hive_t_REG_SZ,
		REGISTRY_BASE_DECIMAL,"a")==0&&!hive.dirty,
		"untouched text writes nothing");
	check(registry_value_store(&hive,"","Sz","SZ",hive_t_REG_SZ,
		REGISTRY_BASE_DECIMAL,NULL)==0&&
		regedit_get_value(&hive,"","SZ",&value)==0&&
		value.length==sizeof(text),"a change of case keeps the value");
	regedit_data_free(&value);
	check(registry_value_store(&hive,"","SZ","Binary",hive_t_REG_SZ,
		REGISTRY_BASE_DECIMAL,NULL)<0&&errno==EEXIST,
		"a rename does not replace another value");
	check(registry_value_store(&hive,"",NULL,"binary",hive_t_REG_SZ,
		REGISTRY_BASE_DECIMAL,"x")<0&&errno==EEXIST,
		"a new value does not replace another value");
	check(registry_value_store(&hive,"","Absent","Other",hive_t_REG_SZ,
		REGISTRY_BASE_DECIMAL,NULL)<0&&errno==ENOENT,
		"a rename needs the value");
	test_summary_cut(&hive);
	regedit_close(&hive);
}

static int model_mkdir(const char*key,const char*stamp){
	size_t count=0;
	const script_api*apis=registry_editor_model_apis(&count),*apply=NULL;
	script_value args[3]={{0}},result={0};
	int rc=-1,saved;
	for(size_t index=0;index<count;index++)
		if(!strcmp(apis[index].name,"reg.apply"))apply=&apis[index];
	args[0].value=ipcbus_value_string(TEST_HIVE);
	args[1].value=ipcbus_value_string("mkdir");
	args[2].value=ipcbus_value_map();
	if(apply&&args[2].value&&
		!ipcbus_value_set(args[2].value,"key",ipcbus_value_string(key))&&
		!ipcbus_value_set(args[2].value,"stamp",ipcbus_value_string(stamp)))
		rc=apply->call(NULL,args,3,&result);
	saved=errno;
	for(size_t index=0;index<3;index++)ipcbus_value_free(args[index].value);
	ipcbus_value_free(result.value);
	errno=saved;
	return rc;
}

/* What the XML front end relies on: an outdated view writes nothing. */
static void test_model_apis(void){
	char shown[USER_FILE_STAMP_MAX],written[USER_FILE_STAMP_MAX],after[USER_FILE_STAMP_MAX];
	if(gui_test_make_hive(TEST_HIVE)<0||
		user_file_stamp(TEST_HIVE,shown,sizeof(shown))<0){
		check(false,"make the model fixture");
		return;
	}
	check(model_mkdir("First",shown)==0&&
		user_file_stamp(TEST_HIVE,written,sizeof(written))==0&&
		strcmp(shown,written),"a change to the shown file is written");
	errno=0;
	check(model_mkdir("Second",shown)<0&&errno==ESTALE&&
		user_file_stamp(TEST_HIVE,after,sizeof(after))==0&&!strcmp(written,after),
		"a file changed since it was shown is not written");
}

int main(void){
	(void)textdomain("registry-editor");
	test_value_codec();
	test_model_apis();
	unlink(TEST_HIVE);
	check(prepare_hive()==0,"generate a registry hive fixture");
	test_window();
	unlink(TEST_HIVE),unlink(TEST_REG);
	if(failures){
		printf("registry-editor selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("registry-editor selftest: all checks passed");
	return 0;
}
