/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../gui/tests/window-fake.h"
#define BOOTMENU_SELFTEST
#include"../ui.c"
#include<stdio.h>
#include<string.h>

static window_fake test_fake;
static bootmenu_ui test_ui;
static bootmenu_list test_external;

static void bootmenu_ui_test_publish(
	bootmenu_ui*ui,const bootmenu_list*external
){
	ipcbus_writer writer;
	ipcbus_message message={.type=IPCBUS_MSG_CHANGED};
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,1,external);
	message.value=ipcbus_view_root(writer.buf,writer.len,NULL);
	bootmenu_ui_on_entries(0,0,&message,ui);
	ipcbus_writer_fini(&writer);
}

unsigned bootmenu_ui_selftest(void){
	bootmenu_ui*ui=&test_ui;
	window_fake*fake=&test_fake;
	bootmenu_list*external=&test_external;
	struct aux_lv_window_create options={
		.output=0,.width=800,.height=600,.dpi=SHELL_PREFS_DPI_DEFAULT,
	};
	bootmenu_entry*entry;
	unsigned failures=0;
	unsigned before;
	memset(ui,0,sizeof(*ui));
	memset(external,0,sizeof(*external));
	ui->output=0,ui->width=800,ui->height=600,ui->dpi=SHELL_PREFS_DPI_DEFAULT;
	ui->theme=SHELL_PREFS_THEME_DARK;
	ui->theme_pack=SHELL_PREFS_THEME_PACK_DEFAULT;
	ui->default_id="windows:sda7",ui->timeout=-1;
	ui->entries_watch=-1,ui->shown_watch=-1;
	window_fake_init(fake,800,600);
	options.title="Boot Menu";
	options.start_hidden=true,options.ops=&window_fake_ops,options.ops_opaque=fake;
	if(aux_lv_init()<0)failures++;
	ui->window=aux_lv_window_create(&options);
	if(!ui->window)failures++;
	if(ui->window){
		ui->screen=aux_lv_window_screen(ui->window);
		ui->group=lv_group_get_default();
		bootmenu_ui_build(ui);
		entry=bootmenu_list_add(external);
		if(!entry)failures++;
		else{
			strcpy(entry->id,"external-linux/item");
			entry->action=BOOTMENU_ACTION_FOLDER;
			before=failures;
			bootmenu_ui_test_publish(ui,external);
			if(strcmp(ui->default_id,"windows:sda7")||
				strcmp(ui->list.entries[ui->selected].id,BOOTMENU_ID_AUXILIARYOS)||
				ui->countdown||ui->booting||ui->boot_requested||
				ui->default_fallback_warned)failures++;
			if(failures==before)printf(
				"bootmenu UI test A: delayed entries keep the configured default\n"
			);
			else printf("FAIL: bootmenu UI test A: delayed entries\n");
			entry=bootmenu_list_add(external);
			if(!entry)failures++;
			else{
				strcpy(entry->id,"windows:sda7");
				entry->action=BOOTMENU_ACTION_EFI;
				before=failures;
				bootmenu_ui_test_publish(ui,external);
				if(strcmp(ui->default_id,"windows:sda7")||
					strcmp(ui->list.entries[ui->selected].id,"windows:sda7")||
					ui->countdown||ui->booting)failures++;
				if(failures==before)printf(
					"bootmenu UI test A: later Windows entry is selected\n"
				);
				else printf("FAIL: bootmenu UI test A: later Windows selection\n");
			}
		}
		ui->default_id="missing:id";
		ui->default_fallback_warned=false;
		ui->chosen=false,ui->booting=false,ui->timeout=-1;
		ui->boot_requested=false;
		before=failures;
		bootmenu_ui_boot(ui);
		if(strcmp(ui->default_id,BOOTMENU_ID_AUXILIARYOS)||ui->timeout!=-1||
			ui->countdown||ui->booting||ui->boot_requested)
			failures++;
		if(failures==before)printf(
			"bootmenu UI test B: fallback preserves timeout -1 (no auto-boot)\n"
		);
		else printf("FAIL: bootmenu UI test B: timeout -1\n");
		ui->default_id="missing:id";
		ui->default_fallback_warned=false,ui->timeout=7;
		ui->boot_requested=false;
		before=failures;
		bootmenu_ui_boot(ui);
		if(strcmp(ui->default_id,BOOTMENU_ID_AUXILIARYOS)||ui->timeout!=7||
			!ui->countdown||ui->remaining!=7||ui->booting||ui->boot_requested)
			failures++;
		if(failures==before)printf(
			"bootmenu UI test B: fallback preserves custom timeout 7\n"
		);
		else printf("FAIL: bootmenu UI test B: timeout 7\n");
		bootmenu_ui_cancel_countdown(ui);
	}
	bootmenu_list_clear(external);
	if(ui->window)aux_lv_window_destroy(ui->window),ui->window=NULL;
	bootmenu_ui_destroy(ui);
	window_fake_fini(fake);
	aux_lv_deinit();
	if(!failures)printf("bootmenu UI selftest: all checks passed\n");
	return failures;
}
