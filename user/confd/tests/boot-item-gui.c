#include "../confd.h"
#include "../../bootmenu/item-manager.c"
#include "../../bootmenu/ui.c"
#include "../../bootmgrd/bootmgrd.h"
#include "../../gui/tests/window-fake.h"
#include <gui/lvgl-fonts.h>
#include <gui/shell-prefs.h>
#include <tests/wait.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#define GUI_ITEM_STORE "/tmp/confd-boot-item-gui.json"

static int test_update(int bus,const boot_item*original,const boot_item*item){
	ipcbus_writer writer;
	ipcbus_value*value;
	int result,saved;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"original");
	value=original?boot_item_encode(original):ipcbus_value_null();
	if(!value){ipcbus_writer_fini(&writer);return -1;}
	ipcbus_value_write(value,&writer);ipcbus_value_free(value);
	ipcbus_write_key(&writer,"item");
	value=item?boot_item_encode(item):ipcbus_value_null();
	if(!value){ipcbus_writer_fini(&writer);return -1;}
	ipcbus_value_write(value,&writer);ipcbus_value_free(value);
	ipcbus_write_map_end(&writer);
	result=writer.error?-(errno=writer.error):
		bootmgrd_update_items(bus,ipcbus_view_root(writer.buf,writer.len,NULL));
	saved=errno;ipcbus_writer_fini(&writer);errno=saved;
	return result;
}

void confd_test_boot_item_restart_prepare(int bus,void(*check)(bool,const char*)){
	static boot_item persistent,transient;
	strcpy(persistent.id,"restart-persistent");
	strcpy(persistent.name,"Persistent");
	persistent.mode=BOOT_ITEM_FOLDER;
	persistent.persist=true;
	strcpy(transient.id,"restart-transient");
	strcpy(transient.name,"Transient");
	transient.mode=BOOT_ITEM_FOLDER;
	check(test_update(bus,NULL,&persistent)==0&&test_update(bus,NULL,&transient)==0,
		"boot manager flushes persistent and transient items");
}

void confd_test_boot_item_restart_verify(int bus,void(*check)(bool,const char*)){
	static boot_item loaded;
	bool persistent=boot_item_load(bus,"restart-persistent",&loaded)==0&&loaded.persist;
	bool transient=boot_item_load(bus,"restart-transient",&loaded)<0&&errno==ENOENT;
	check(persistent&&transient,"boot manager restart restores only persistent items");
}

static bool service_ready;

static void service_up(int bus,int sub,const ipcbus_message*message,void*data){
	(void)bus;(void)sub;(void)data;
	if(message->type==IPCBUS_MSG_UP)service_ready=true;
}

static void service_permissions(int bus,void(*check)(bool,const char*)){
	pid_t service,client;
	int watch,status=0;
	service_ready=false;
	watch=ipcbus_watch_method(bus,BOOTMGR_BUS_PATH,"UpdateItems",service_up,NULL);
	fflush(stdout);
	service=fork();
	if(!service){
		char*const argv[]={"bootd","bootd",NULL};
		unsetenv("ESYSMGR_STARTUP_FD");
		execv("/bin/bootd",argv);_exit(127);
	}
	test_wait_while(watch>=0&&service>0&&!service_ready)ipcbus_poll(bus,100);
	if(watch>=0)ipcbus_close(watch);
	check(service>0&&service_ready,"boot manager service starts for permission integration");
	if(service<=0)return;
	if(!service_ready){kill(service,SIGTERM);waitpid(service,&status,0);return;}
	client=fork();
	if(!client){
		static boot_item item,original;
		boot_item_list list={0};
		ipcbus_value*direct=NULL;
		int connection;
		if(setgroups(0,NULL)||setgid(BOOTMGRD_BOOT_GID)||setuid(65534)||
		   (connection=ipcbus_create())<0)_exit(1);
		strcpy(item.id,"service-test");strcpy(item.name,"Service test");
		item.mode=BOOT_ITEM_FOLDER;item.persist=true;
		if(boot_item_manage(connection,NULL,&item)<0||
		   boot_item_manage_list(connection,&list)<0||list.count!=1)_exit(2);
		original=item;strcpy(item.name,"Updated");
		if(boot_item_manage(connection,&original,&item)<0||
		   boot_item_manage(connection,&item,NULL)<0)_exit(3);
		if(conf_get(connection,BOOT_ITEM_NAMESPACE,"/boot/configs",&direct)>=0||errno!=EACCES)_exit(4);
		boot_item_list_clear(&list);ipcbus_destroy(connection);_exit(0);
	}
	check(client>0&&waitpid(client,&status,0)==client&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"boot group edits persist through the service without direct namespace access");
	if(status)printf("boot item service group client status %d\n",status);
	client=fork();status=0;
	if(!client){
		static boot_item item;
		int connection;
		if(setgroups(0,NULL)||setgid(65534)||setuid(65534)||(connection=ipcbus_create())<0)_exit(1);
		strcpy(item.id,"denied");strcpy(item.name,"Denied");item.mode=BOOT_ITEM_FOLDER;
		if(boot_item_manage(connection,NULL,&item)>=0||errno!=EACCES)_exit(2);
		ipcbus_destroy(connection);_exit(0);
	}
	check(client>0&&waitpid(client,&status,0)==client&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"other users cannot edit boot items through the service");
	kill(service,SIGTERM);
	check(waitpid(service,&status,0)==service&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"boot manager service stops cleanly after integration");
}

// press the action a user would read as text, wherever the dialog puts it
static void editor_action(item_manager*manager,const char*text){
	lv_obj_t*footer=lv_msgbox_get_footer(manager->editor);
	uint32_t count=footer?lv_obj_get_child_count(footer):0;
	for(uint32_t index=0;index<count;index++){
		lv_obj_t*button=lv_obj_get_child(footer,(int32_t)index);
		lv_obj_t*label=lv_obj_get_child_by_type(button,0,&lv_label_class);
		if(!label||strcmp(lv_label_get_text(label),text))continue;
		lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
		return;
	}
	printf("boot item editor has no %s action\n",text);
}

void confd_test_boot_item_gui(int bus,void(*check)(bool,const char*)){
	static window_fake output;
	static boot_item blank,draft,original,loaded,folder;
	struct aux_lv_window_create options={
		.width=820,.height=560,.title="Boot items",
		.ops=&window_fake_ops,.ops_opaque=&output,
	};
	item_manager manager={.bus=bus,.draft=&draft,.original=&original,
		.load=boot_item_list_load,.update=test_update};
	aux_lv_window*window;
	lv_obj_t*screen;
	confd_store disk={0};
	ipcbus_value*saved=NULL;
	bool ok;
	window_fake_init(&output,1024,768);
	if(aux_lv_init()<0||!(window=aux_lv_window_create(&options))){
		check(false,"boot item editor opens a window");
		window_fake_fini(&output);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	manager.dialog = aux_m3_dialog(screen, "Manage boot items", NULL);
	manager.status = aux_m3_text(lv_msgbox_get_content(manager.dialog),
				     AUX_M3_TEXT_BODY_SMALL, "");
	manager.list_view = lv_obj_create(lv_msgbox_get_content(manager.dialog));
	manager.selected = SIZE_MAX;
	strcpy(folder.id,"gui-folder");
	strcpy(folder.name,"GUI folder");
	folder.mode=BOOT_ITEM_FOLDER;
	folder.enabled=folder.shown=true;
	folder.persist=true;
	check(boot_item_save(bus,&folder)==0&&item_refresh(&manager)==0,
		"boot item editor loads available parent folders");
	memset(&blank,0,sizeof(blank));
	blank.enabled=blank.shown=blank.persist=true;
	for(unsigned kind=BOOT_ITEM_EFI;kind<=BOOT_ITEM_UEFI_OPTION;kind++){
		static const char*const ids[]={"", "gui-efi", "gui-linux", "gui-uefi"};
		manager.editing=false;
		item_editor_open(&manager,&blank);
		lv_textarea_set_text(manager.field[FIELD_ID],ids[kind]);
		lv_textarea_set_text(manager.field[FIELD_NAME],ids[kind]);
		lv_dropdown_set_selected(manager.mode,kind);
		if(kind==BOOT_ITEM_EFI){
			lv_textarea_set_text(manager.field[FIELD_EFI_PATH],"/boot/loader.efi");
			lv_textarea_set_text(manager.field[FIELD_EFI_OPTIONS],"option text");
			lv_obj_add_state(manager.widechar,LV_STATE_CHECKED);
		}else if(kind==BOOT_ITEM_LINUX){
			lv_dropdown_set_selected(manager.field[FIELD_PARENT],1);
			lv_textarea_set_text(manager.field[FIELD_KERNEL],"/boot/Image");
			lv_textarea_set_text(manager.field[FIELD_INITRD],"/boot/one\n/boot/two");
			lv_textarea_set_text(manager.field[FIELD_DTBO],"/boot/one.dtbo\n/boot/two.dtbo");
			lv_textarea_set_text(manager.field[FIELD_DTB],"/boot/tree.dtb");
			lv_textarea_set_text(manager.field[FIELD_CMDLINE],"console=ttyS0");
			lv_textarea_set_text(manager.field[FIELD_MEMORY_BASE],"1000");
			lv_textarea_set_text(manager.field[FIELD_MEMORY_END],"3000");
			lv_obj_add_state(manager.flags[1],LV_STATE_CHECKED);
		}else{
			static const char*const names[]={"Boot0001","Boot1234","Boot1234","BootOrder","BootG000"};
			ipcbus_writer discovered;
			ipcbus_writer_init(&discovered,NULL,0);
			ipcbus_write_map_begin(&discovered);
			ipcbus_write_key(&discovered,"Variables");
			ipcbus_write_array_begin(&discovered);
			for(size_t index=0;index<sizeof(names)/sizeof(*names);index++){
				ipcbus_write_map_begin(&discovered);
				ipcbus_write_key(&discovered,"Name");
				ipcbus_write_string(&discovered,names[index]);
				ipcbus_write_map_end(&discovered);
			}
			ipcbus_write_array_end(&discovered);
			ipcbus_write_map_end(&discovered);
			item_options_set(&manager,ipcbus_view_root(discovered.buf,discovered.len,NULL),0x1234,true);
			check(!discovered.error&&manager.option_count==2&&lv_dropdown_get_selected(manager.options)==2,
				"boot item editor lists distinct valid firmware options");
			lv_obj_send_event(manager.options,LV_EVENT_VALUE_CHANGED,NULL);
			check(!strcmp(lv_textarea_get_text(manager.field[FIELD_OPTION]),"1234"),
				"selecting a firmware option fills the saved value");
			ipcbus_writer_fini(&discovered);
		}
		editor_action(&manager,_("Save"));
		ok=!manager.editor&&boot_item_load(bus,ids[kind],&loaded)==0;
		check(ok,"boot item editor saves through confd");
		if(!ok){
			if(manager.editor)editor_action(&manager,_("Cancel"));
			continue;
		}
		manager.editing=true;
		item_editor_open(&manager,&loaded);
		ok=kind==BOOT_ITEM_EFI?
			!strcmp(lv_textarea_get_text(manager.field[FIELD_EFI_PATH]),"/boot/loader.efi")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_EFI_OPTIONS]),"option text")&&
			lv_obj_has_state(manager.widechar,LV_STATE_CHECKED):
			kind==BOOT_ITEM_LINUX?
			!strcmp(lv_textarea_get_text(manager.field[FIELD_KERNEL]),"/boot/Image")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_INITRD]),"/boot/one\n/boot/two")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_DTBO]),"/boot/one.dtbo\n/boot/two.dtbo")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_DTB]),"/boot/tree.dtb")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_CMDLINE]),"console=ttyS0")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_MEMORY_BASE]),"1000")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_MEMORY_SIZE]),"2000")&&
			!strcmp(lv_textarea_get_text(manager.field[FIELD_MEMORY_END]),"3000")&&
			lv_dropdown_get_selected(manager.field[FIELD_PARENT])==1&&
			lv_obj_has_state(manager.flags[1],LV_STATE_CHECKED):
			!strcmp(lv_textarea_get_text(manager.field[FIELD_OPTION]),"1234");
		check(ok,"boot item editor restores the saved fields");
		if(kind==BOOT_ITEM_LINUX){
			lv_textarea_set_text(manager.field[FIELD_MEMORY_SIZE],"4000");
			lv_obj_send_event(manager.field[FIELD_MEMORY_SIZE],LV_EVENT_DEFOCUSED,NULL);
			check(!strcmp(lv_textarea_get_text(manager.field[FIELD_MEMORY_END]),"5000"),
				"editing a region size updates its end");
			lv_textarea_set_text(manager.field[FIELD_MEMORY_END],"4000");
			lv_obj_send_event(manager.field[FIELD_MEMORY_END],LV_EVENT_DEFOCUSED,NULL);
			check(!strcmp(lv_textarea_get_text(manager.field[FIELD_MEMORY_SIZE]),"3000"),
				"editing a region end updates its size");
			lv_textarea_set_text(manager.field[FIELD_MEMORY_SIZE],"1000");
			editor_action(&manager,_("Save"));
			check(manager.editor&&boot_item_load(bus,ids[kind],&loaded)==0&&
				loaded.extra.linux_data.memory.size==0x2000,
				"inconsistent region bounds leave the saved item intact");
		}
		if(kind==BOOT_ITEM_UEFI_OPTION){
			lv_textarea_set_text(manager.field[FIELD_OPTION],"+123");
			editor_action(&manager,_("Save"));
			check(manager.editor&&boot_item_load(bus,ids[kind],&loaded)==0&&
				loaded.extra.uefi_option==0x1234,
				"invalid firmware option leaves the saved item intact");
		}
		if(manager.editor)editor_action(&manager,_("Cancel"));
	}
	{
		bootmenu_list entries={0};
		bool found=false;
		ok=bootmgrd_scan_items(bus,&entries)==0;
		for(size_t index=0;index<entries.count;index++)
			if(!strcmp(entries.entries[index].id,"item:gui-linux")&&
			   !strcmp(entries.entries[index].parent,"item:gui-folder"))found=true;
		check(ok&&found,"boot manager publishes the saved item under its folder");
		bootmenu_list_clear(&entries);
		folder.shown=false;
		ok=boot_item_save(bus,&folder)==0&&bootmgrd_scan_items(bus,&entries)==0;
		found=false;
		for(size_t index=0;index<entries.count;index++)
			if(!strcmp(entries.entries[index].id,"item:gui-linux"))found=true;
		check(ok&&!found,"a hidden folder hides its descendants");
		bootmenu_list_clear(&entries);
		folder.shown=true;
		check(boot_item_save(bus,&folder)==0,"restore the shown folder");
	}
	ok=conf_save(bus,BOOT_ITEM_NAMESPACE,GUI_ITEM_STORE,NULL)==0&&
		confd_load(&disk,GUI_ITEM_STORE,NULL,false,false)==0&&
		(saved=confd_get(&disk,"/boot/configs/gui-linux",false))&&
		boot_item_decode(&loaded,saved)==0&&loaded.persist&&
		loaded.extra.linux_data.initrd_count==2&&loaded.extra.linux_data.dtbo_count==2&&
		loaded.extra.linux_data.skip_dtb&&loaded.extra.linux_data.memory.size==0x2000&&
		!strcmp(loaded.parent,"gui-folder");
	check(ok,"boot item editor data survives a configuration reload");
	ipcbus_value_free(saved);
	confd_clear(&disk);
	if(boot_item_load(bus,"gui-folder",&folder)==0){
		original=folder;
		strcpy(folder.id,"gui-renamed");
		check(test_update(bus,&original,&folder)==0&&
			boot_item_load(bus,"gui-linux",&loaded)==0&&!strcmp(loaded.parent,"gui-renamed")&&
			boot_item_load(bus,"gui-folder",&loaded)<0&&errno==ENOENT,
			"renaming a folder atomically updates its child references");
		check(test_update(bus,&original,&folder)<0&&errno==EAGAIN,
			"a stale rename cannot overwrite newer configuration");
	}
	(void)boot_item_delete(bus,"gui-efi");
	(void)boot_item_delete(bus,"gui-linux");
	(void)boot_item_delete(bus,"gui-uefi");
	(void)boot_item_delete(bus,"gui-renamed");
	(void)boot_item_delete(bus,"gui-folder");
	service_permissions(bus,check);
	boot_item_list_clear(&manager.list);
	aux_m3_dialog_close(manager.dialog);
	{
		static bootmenu_ui menu;
		bootmenu_entry*entry;
		menu.window=window;menu.screen=screen;menu.width=820;menu.app=true;menu.theme_pack="";
		bootmenu_ui_build(&menu);
		entry=bootmenu_list_add(&menu.list);
		if(entry){strcpy(entry->id,"item:folder");entry->action=BOOTMENU_ACTION_FOLDER;}
		entry=bootmenu_list_add(&menu.list);
		if(entry){
			strcpy(entry->id,"item:child");strcpy(entry->parent,"item:folder");
			entry->action=BOOTMENU_ACTION_EFI;
		}
		ok=menu.list.count==2&&bootmenu_ui_add_cards(&menu,0)==0;
		if(ok){
			bootmenu_ui_folder(&menu,NULL,false);
			ok=menu.selected==0&&lv_obj_has_flag(menu.cards[1],LV_OBJ_FLAG_HIDDEN);
			bootmenu_ui_boot(&menu);
			ok=ok&&!strcmp(menu.folder,"item:folder")&&menu.selected==1&&
				lv_obj_has_flag(menu.cards[0],LV_OBJ_FLAG_HIDDEN)&&
				!lv_obj_has_flag(menu.cards[1],LV_OBJ_FLAG_HIDDEN);
			lv_obj_send_event(menu.back_button,LV_EVENT_CLICKED,NULL);
			ok=ok&&!menu.folder[0]&&menu.selected==0&&
				lv_obj_has_flag(menu.cards[1],LV_OBJ_FLAG_HIDDEN);
		}
		check(ok,"boot menu enters a folder and returns to its parent");
		if(ok){
			struct window_event event={.type=WINDOW_EVENT_KEYBOARD_KEY};
			event.input.input_type=EV_KEY;
			event.input.input_code=KEY_BACK;
			event.input.input_value=1;
			bootmenu_ui_boot(&menu);
			ok=!strcmp(menu.folder,"item:folder");
			bootmenu_ui_observe(&menu,window,&event);
			ok=ok&&!menu.folder[0]&&menu.selected==0&&
				lv_obj_has_flag(menu.cards[1],LV_OBJ_FLAG_HIDDEN);
			check(ok,"the Back key returns from a boot menu folder");
		}
		bootmenu_ui_clear_cards(&menu);free(menu.cards);
		for(size_t index=0;index<menu.icon_count;index++)
			if(menu.icons[index].image)gui_image_put(menu.icons[index].image);
		bootmenu_list_clear(&menu.list);
	}
	aux_lv_window_destroy(window);
	window_fake_fini(&output);
	unlink(GUI_ITEM_STORE);
}
