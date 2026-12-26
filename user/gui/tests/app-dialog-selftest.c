/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * An application's dialog can go without the application closing it: by a
 * click beside it, by the rebuild a theme or language change asks for, and
 * with the window. No pointer to it may be left behind.
 */

#include"../../acpi/acpi-private.h"
#include"../../clipboard/clipboard-private.h"
#include"../../confmgr/ui.h"
#include"../../mount-manager/mount-manager-private.h"
#include"window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

#define SETTLE_MS 250
#define ACPI_TEST_TABLE "/tmp/app-dialog-selftest.table"
#define ACPI_TEST_SAVED "/tmp/app-dialog-selftest.aml"

static unsigned failures;
static window_fake window_mock;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static aux_lv_window*window_open(const char*title){
	aux_lv_window*window;
	lv_display_t*display;
	window_fake_init(&window_mock,800,600);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	window=aux_lv_window_create(&(struct aux_lv_window_create){
		.width=800,.height=600,.title=title,
		.ops=&window_fake_ops,.ops_opaque=&window_mock,
	});
	check(window!=NULL,"open a window");
	if(!window){
		window_fake_fini(&window_mock);
		return NULL;
	}
	display=lv_obj_get_display(aux_lv_window_screen(window));
	(void)aux_m3_theme_init(display,SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(display);
	return window;
}

static void window_close(aux_lv_window*window){
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
}

static bool press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node;
	if(aux_lv_window_poll(window,SETTLE_MS)<0)return false;
	node=window_fake_accessibility_find(&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON);
	if(!node)return false;
	window_fake_accessibility_action(
		&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
	);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,SETTLE_MS)==0;
}

static struct window_event key_event(uint16_t code){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.window_id=WINDOW_UAPI_ID_AUTO,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
}

/* The button at the end of a dialog: Cancel comes first. */
static void click_action(lv_obj_t*dialog,int32_t index){
	lv_obj_t*footer=dialog?lv_msgbox_get_footer(dialog):NULL;
	lv_obj_t*button=footer?lv_obj_get_child(footer,index):NULL;
	check(button!=NULL,"the dialog has its button");
	if(button)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
}

static void test_hold(void){
	aux_lv_window*window=window_open("Hold");
	lv_obj_t*first,*second,*slot=NULL;
	if(!window)return;
	first=lv_obj_create(aux_lv_window_screen(window));
	second=lv_obj_create(aux_lv_window_screen(window));
	check(aux_m3_hold(&slot,first)==first&&slot==first,"a slot holds its object");
	(void)aux_m3_hold(&slot,second);
	lv_obj_delete(first);
	check(slot==second,"an object that is gone leaves the slot of a newer one alone");
	lv_obj_delete(second);
	check(!slot,"and clears its own");
	check(!aux_m3_hold(&slot,NULL)&&!slot,"nothing made is nothing held");
	window_close(window);
}

static void test_acpi(void){
	static acpi_ui ui;
	static const char saved[]="Saved TEST to " ACPI_TEST_SAVED;
	struct{
		char signature[4];
		uint32_t length;
		uint8_t revision,checksum;
		char oem_id[6],oem_table_id[8];
		uint32_t oem_revision;
		char creator[4];
		uint32_t creator_revision;
	}__attribute__((packed)) table={
		.signature={'T','E','S','T'},.length=sizeof(table),.revision=2,
		.oem_id={'A','U','X','O','S',' '},.oem_table_id={'T','A','B','L','E',' ',' ',' '},
	};
	uint8_t sum=0;
	aux_lv_window*window;
	lv_obj_t*row;
	FILE*file=fopen(ACPI_TEST_TABLE,"w");
	for(size_t index=0;index<sizeof(table);index++)sum=(uint8_t)(sum+((const uint8_t*)&table)[index]);
	table.checksum=(uint8_t)-sum;
	check(file&&fwrite(&table,sizeof(table),1,file)==1,"write a table");
	if(file)(void)fclose(file);
	if(!(window=window_open("ACPI")))return;
	acpi_ui_init(&ui);
	ui.title="ACPI";
	acpi_ui_build(aux_lv_window_screen(window),&ui);
	ui.count=0;
	check(acpi_table_append(ACPI_TEST_TABLE,ui.entries,ACPI_ENTRY_MAX,&ui.count)==0&&ui.count==1,
		"the table is listed");
	acpi_ui_show(&ui);
	row=ui.item_count?ui.items[0]:NULL;
	check(row!=NULL,"the table has a row");
	if(row){
		lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
		check(ui.dialog&&ui.dialog_path,"the row opens its dialog");
		if(ui.dialog_path)lv_textarea_set_text(aux_m3_text_field_input(ui.dialog_path),ACPI_TEST_SAVED);
		click_action(ui.dialog,1);
		check(!ui.dialog&&!strcmp(lv_label_get_text(ui.status),saved),
			"a saved table is reported by the path that was typed");
		row=ui.items[0];
		lv_obj_send_event(row,LV_EVENT_CLICKED,NULL);
		check(ui.dialog!=NULL,"open it again");
		lv_obj_clean(aux_lv_window_screen(window));
		check(!ui.dialog&&!ui.dialog_path&&!ui.dialog_error&&!ui.list&&!ui.status,
			"a rebuild leaves nothing of the old screen behind");
		acpi_ui_build(aux_lv_window_screen(window),&ui);
	}
	/* As the host does it, and main() once more after it. */
	acpi_ui_destroy(&ui);
	window_close(window);
	check(!ui.list&&!ui.status,"nor does the end of the window");
	if(!ui.list)acpi_ui_destroy(&ui);
	(void)unlink(ACPI_TEST_TABLE);
	(void)unlink(ACPI_TEST_SAVED);
}

static void test_clipboard(void){
	static clipboard_ui ui;
	aux_lv_window*window=window_open("Clipboard");
	if(!window)return;
	clipboard_ui_init(&ui);
	ui.title="Clipboard";
	clipboard_ui_build(aux_lv_window_screen(window),&ui);
	check(press(window,"Add into clipboard")&&ui.dialog&&ui.dialog_text,"the plus sign opens the editor");
	lv_obj_clean(aux_lv_window_screen(window));
	check(!ui.dialog&&!ui.dialog_text&&!ui.dialog_error,"a rebuild takes the editor along");
	clipboard_ui_build(aux_lv_window_screen(window),&ui);
	if(!ui.dialog)check(press(window,"Add into clipboard")&&ui.dialog,"which opens again on the new screen");
	clipboard_ui_destroy(&ui);
	window_close(window);
	check(!ui.dialog&&!ui.list&&!ui.status,"the end of the window leaves no list behind");
	if(!ui.list)clipboard_ui_destroy(&ui);
}

static void test_mount_manager(void){
	static mount_manager_ui ui;
	static const char*const dialogs[]={"add a mount","make a RAM disk"};
	aux_lv_window*window=window_open("Mounts");
	if(!window)return;
	for(size_t index=0;index<sizeof(dialogs)/sizeof(*dialogs);index++){
		char message[96];
		lv_obj_clean(aux_lv_window_screen(window));
		mount_manager_ui_init(&ui);
		ui.mount_prefill=index==0,ui.ramdisk_prefill=index==1;
		mount_manager_ui_build(aux_lv_window_screen(window),&ui);
		snprintf(message,sizeof(message),"the dialog to %s opens",dialogs[index]);
		check(ui.dialog&&ui.target,message);
		ui.mount_prefill=ui.ramdisk_prefill=false;
		lv_obj_clean(aux_lv_window_screen(window));
		snprintf(message,sizeof(message),"the dialog to %s is forgotten with the screen",dialogs[index]);
		check(!ui.dialog&&!ui.dialog_error&&!ui.source&&!ui.target&&!ui.type&&!ui.options,message);
		if(ui.dialog)goto done;
		mount_manager_ui_build(aux_lv_window_screen(window),&ui);
		check(!mount_manager_ui_back(&ui),"Back finds no dialog on the new screen");
		mount_manager_ui_destroy(&ui);
	}
	/* No such device: what matters is that the request gets as far as being tried. */
	lv_obj_clean(aux_lv_window_screen(window));
	mount_manager_ui_init(&ui);
	ui.mount_prefill=true;
	snprintf(ui.initial_source,sizeof(ui.initial_source),"/dev/app-dialog-selftest");
	mount_manager_ui_build(aux_lv_window_screen(window),&ui);
	click_action(ui.dialog,1);
	check(ui.dialog&&ui.dialog_error&&lv_label_get_text(ui.dialog_error)[0]&&
		strcmp(lv_label_get_text(ui.dialog_error),"Enter a device and an absolute target"),
		"a complete request is tried with the type that was chosen");
	check(mount_manager_ui_back(&ui)&&!ui.dialog,"Back closes the dialog");
done:
	mount_manager_ui_destroy(&ui);
	window_close(window);
}

/* The scrim of the topmost dialog, which takes the clicks beside it. */
static lv_obj_t*backdrop(aux_lv_window*window){
	lv_obj_t*top=lv_display_get_layer_top(lv_obj_get_display(aux_lv_window_screen(window)));
	for(int32_t index=(int32_t)lv_obj_get_child_count(top)-1;index>=0;index--){
		lv_obj_t*child=lv_obj_get_child(top,index);
		if(lv_obj_check_type(child,&lv_msgbox_backdrop_class))return child;
	}
	return NULL;
}

static void test_confmgr(void){
	const struct window_event focus={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN,.window_id=WINDOW_UAPI_ID_AUTO,
	};
	const struct window_event escape=key_event(KEY_ESC);
	aux_lv_window*window=window_open("Config Manager");
	lv_obj_t*scrim;
	if(!window)return;
	check(confmgr_ui_init(0)==0,"the configuration window starts");
	confmgr_build(aux_lv_window_screen(window),NULL);
	check(confmgr_event(&focus,NULL)==AUX_LV_APP_EVENT_NONE,"it has the keyboard");
	check(press(window,"More actions")&&(scrim=backdrop(window)),"the menu opens");
	if((scrim=backdrop(window)))lv_obj_send_event(scrim,LV_EVENT_CLICKED,NULL);
	check(!backdrop(window),"a click beside the menu closes it");
	check(confmgr_event(&escape,NULL)==AUX_LV_APP_EVENT_QUIT,"and Escape then finds no dialog to close");
	check(press(window,"More actions")&&backdrop(window),"the menu opens again");
	/* The window's end takes the dialog along; what main() does after it must not. */
	window_close(window);
	confmgr_ui_destroy();
	confmgr_ui_destroy();
}

int main(void){
	(void)gui_i18n_set_locale("en");
	check(aux_lv_init()==0,"LVGL initializes");
	test_hold();
	test_acpi();
	test_clipboard();
	test_mount_manager();
	test_confmgr();
	if(failures){
		printf("app-dialog selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("app-dialog selftest: all checks passed");
	return 0;
}
