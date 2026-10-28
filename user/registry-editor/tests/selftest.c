/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../registry-editor.h"
#include"../../gui/tests/hive-fixture.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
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
		if((size_t)(uintptr_t)lv_obj_get_user_data(row)==index+1)return row;
	}
	return NULL;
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
		lv_obj_get_child_count(app.tree)==app.key_count&&
		lv_obj_get_child_count(app.value_list)<=app.value_count+1,
		"the key tree and value list show the hive");
	check(find_button("Import registry file")&&find_button("Export registry file")&&
		find_button("New key")&&find_button("New value")&&
		find_button("Delete key")&&find_button("Delete selected value"),
		"the toolbar actions have accessibility names");
	if(app.key_count>2){
		lv_obj_t*target=lv_obj_get_child(app.tree,2);
		char*expected=strdup(app.keys[2].path);
		lv_obj_t*extra=lv_obj_create(app.tree);
		lv_obj_move_to_index(extra,0);
		lv_obj_send_event(target,LV_EVENT_CLICKED,NULL);
		check(expected&&app.selected&&!strcmp(app.selected,expected)&&
			app.selected_row==target,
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
		check(aux_m3_vlist_set_count(app.value_vlist,SIZE_MAX)<0&&errno==EOVERFLOW&&
			value_row(0)&&lv_obj_get_scroll_bottom(app.value_list)==content-
				lv_obj_get_content_height(app.value_list),
			"a failed value-list resize preserves the current rows");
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
		lv_obj_t*item=lv_obj_get_child(app.value_list,(int32_t)index);
		lv_obj_send_event(item,LV_EVENT_CLICKED,NULL);
		check(app.dialog&&app.edit_name&&(!is_multi?strlen(app.edit_name)==399:true),
			"editor retains the complete value name");
		if(app.dialog){
			save_dialog(window);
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
	check(strlen(app.selected)>1024&&app.key_count==41,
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
	aux_lv_window_destroy(window);
	(void)lv_timer_handler();
	check(!app.dialog&&!app.input&&!app.second_input&&
		!regedit_node(&app.hive,"DestroyedForm",false),
		"owner teardown cancels submission and clears form handles");
	registry_editor_destroy(&app);
	window_fake_fini(&window_mock);
}

int main(void){
	(void)textdomain("registry-editor");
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
