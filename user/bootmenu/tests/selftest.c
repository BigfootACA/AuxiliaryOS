/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../bootmenu-private.h"
#include"../bootmenu-ui.h"
#include"../boot-item.h"
#include"../boot-item-form.h"
#include<gui/lvgl-window.h>
#include<lvgl.h>
#include<stdio.h>
#include<string.h>

extern unsigned bootmenu_ui_selftest(void);

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_card_input_focus(void);

static void test_flush_ready(lv_display_t*display,const lv_area_t*area,uint8_t*map){
	(void)area,(void)map;
	lv_display_flush_ready(display);
}

static void test_guid(void){
	static const uint8_t esp[16]={
		0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b,
	};
	uint8_t guid[16];
	check(
		bootmenu_guid_parse("C12A7328-F81F-11D2-BA4B-00A0C93EC93B",guid)==0&&!memcmp(guid,esp,sizeof(esp)),
		"the ESP type GUID parses to its on-disk byte order"
	);
	check(bootmenu_guid_parse("C12A7328F81F-11D2-BA4B-00A0C93EC93B0",guid)<0,"a GUID without its dashes is rejected");
	check(bootmenu_guid_parse("C12A7328-F81F-11D2-BA4B-00A0C93EC93G",guid)<0,"a GUID with a non-hex digit is rejected");
}

static void test_version_compare(void){
	check(bootmenu_version_compare("6.10","6.9")>0,"numeric segments compare by value");
	check(bootmenu_version_compare("6.9","6.10")<0,"a shorter number is older");
	check(bootmenu_version_compare("1.0~rc1","1.0")<0,"a tilde sorts before the release");
	check(bootmenu_version_compare("1.0","1.0-1")<0,"the end of a version sorts before a dash");
	check(bootmenu_version_compare("1.0-1","1.0.1")<0,"a dash sorts before a dot");
	check(bootmenu_version_compare("1.0^1","1.0.1")<0,"a caret sorts before a dot");
	check(bootmenu_version_compare("1.0a","1.01")<0,"letters sort before digits");
	check(bootmenu_version_compare("007","7")==0,"leading zeros do not count");
	check(bootmenu_version_compare("abc","abcde")<0,"a longer word is newer");
	check(bootmenu_version_compare("_1.0","1.0")==0,"characters outside the format are skipped");
}

static void test_boot_counter(void){
	char name[64];
	bool bad;
	strcpy(name,"arch+3-1");
	bootmenu_strip_boot_counter(name,&bad);
	check(!strcmp(name,"arch")&&!bad,"a boot counter with tries left is stripped");
	strcpy(name,"arch+0-3");
	bootmenu_strip_boot_counter(name,&bad);
	check(!strcmp(name,"arch")&&bad,"an entry with no tries left is bad");
	strcpy(name,"arch+5");
	bootmenu_strip_boot_counter(name,&bad);
	check(!strcmp(name,"arch")&&!bad,"a counter without done tries is stripped");
	strcpy(name,"c++");
	bootmenu_strip_boot_counter(name,&bad);
	check(!strcmp(name,"c++")&&!bad,"a plus not followed by digits stays");
	strcpy(name,"a+1x");
	bootmenu_strip_boot_counter(name,&bad);
	check(!strcmp(name,"a+1x"),"a counter must end the name");
}

static void test_bls_ids_include_volume(void){
	char first[BOOTMENU_ID_MAX],second[BOOTMENU_ID_MAX],third[BOOTMENU_ID_MAX];
	check(bootmenu_bls_entry_id(first,sizeof(first),"vda1","bls","auxiliaryos.conf",5)==0&&
		bootmenu_bls_entry_id(second,sizeof(second),"vdb1","bls","auxiliaryos.conf",5)==0&&
		bootmenu_bls_entry_id(third,sizeof(third),"vda1","uki","auxiliaryos.efi",4)==0&&
		strcmp(first,second)&&strcmp(first,third)&&strcmp(first,BOOTMENU_ID_AUXILIARYOS)&&
		!strcmp(first,"vda1:bls:auxiliaryos"),
		"BLS IDs include volume and entry kind without colliding with built-in IDs");
}

static void test_view_policy(void){
	bootmenu_list list={0};
	bootmenu_entry *entry;
	bootmenu_view_policy policy={.order="disk2,disk2,disk0",.hidden="disk1",.next_id="disk2"};
	uint8_t payload[2];
	size_t length=sizeof(payload);
	size_t selected_next=0;
	const char*ids[]={"disk0","disk1","disk2"};
	for(size_t at=0;at<3;at++){
		entry=bootmenu_list_add(&list);
		strlcpy(entry->id,ids[at],sizeof(entry->id));
	}
	bootmenu_view_apply(&list,&policy);
	check(list.count==2&&!strcmp(list.entries[0].id,"disk2")&&!strcmp(list.entries[1].id,"disk0"),
		"the item order and hidden policy are applied");
	check(bootmenu_view_default_index(&list,"disk0",&policy)==0,
		"the one-shot item takes precedence over the default");
	list.entries[0].boot_number=0x1234;
	list.entries[0].boot_number_valid=true;
	list.entries[1].boot_number=7;
	list.entries[1].boot_number_valid=true;
	check(bootmenu_view_key(LV_KEY_RIGHT,0,2,&selected_next)&&selected_next==1,
		"arrow navigation wraps");
	check(!bootmenu_view_is_error_key(LV_KEY_ESC)&&bootmenu_view_is_error_key(LV_KEY_BACKSPACE),
		"escape cancels selection while backspace requests fallback");
	check(bootmenu_view_countdown_key(LV_KEY_ENTER)&&bootmenu_view_countdown_key(LV_KEY_ESC)&&
		bootmenu_view_countdown_key(LV_KEY_LEFT)&&!bootmenu_view_countdown_key('x'),
		"navigation, cancel and action keys abort the countdown");
	check(bootmenu_view_one_shot_payload(&list.entries[0],payload,&length)==0&&
		payload[0]==0x34&&payload[1]==0x12&&length==2,"BootNext uses the entry's boot number");
	length=sizeof(payload);
	strlcpy(list.entries[1].id,"windows:sda1",sizeof(list.entries[1].id));
	check(bootmenu_view_one_shot_payload(&list.entries[1],payload,&length)==0&&
		payload[0]==7&&payload[1]==0,"a Windows UEFI entry id uses its boot number");
	length=sizeof(payload);
	list.entries[1].boot_number_valid=false;
	check(bootmenu_view_one_shot_payload(&list.entries[1],payload,&length)<0,
		"an entry without a boot number is rejected");
	policy.next_once=true;
	bootmenu_view_finish_one_shot(&policy,-EIO);
	check(policy.next_once,"a failed one-shot request stays pending");
	bootmenu_view_finish_one_shot(&policy,0);
	check(!policy.next_once,"a successful one-shot request is consumed");
	bootmenu_list_clear(&list);
}

static void test_view_policy_duplicate_order(void){
	bootmenu_list list={0};
	bootmenu_entry*entry;
	const char*ids[]={"first","second","third"};
	for(size_t at=0;at<3;at++){
		entry=bootmenu_list_add(&list);
		strlcpy(entry->id,ids[at],sizeof(entry->id));
	}
	bootmenu_view_policy policy={.order="first,second,first"};
	bootmenu_view_apply(&list,&policy);
	check(list.count==3&&!strcmp(list.entries[0].id,"first")&&
	      !strcmp(list.entries[1].id,"second")&&!strcmp(list.entries[2].id,"third"),
		"duplicate order tokens neither overflow nor duplicate entries");
	bootmenu_list_clear(&list);
}

static void test_wire_policy(void){
	bootmenu_list source={0},copy={0};
	bootmenu_entry*entry=bootmenu_list_add(&source);
	ipcbus_writer writer={0};
	ipcbus_view value;
	uint64_t generation;
	strlcpy(source.order,"disk1,disk0",sizeof(source.order));
	strlcpy(source.hidden,"disk2",sizeof(source.hidden));
	strlcpy(source.next_id,"disk1",sizeof(source.next_id));
	strlcpy(entry->id,"disk1",sizeof(entry->id));
	entry->boot_number=7;
	entry->boot_number_valid=true;
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,42,&source);
	value=ipcbus_view_root(writer.buf,writer.len,NULL);
	check(bootmenu_wire_read(value,&generation,&copy)==0&&generation==42&&
		!strcmp(copy.order,source.order)&&!strcmp(copy.hidden,source.hidden)&&
		!strcmp(copy.next_id,source.next_id)&&copy.entries[0].boot_number==7,
		"wire preserves the boot policy and boot number");
	ipcbus_writer_fini(&writer);
	bootmenu_list_clear(&copy);
}

static void test_wire_bounds(void){
	bootmenu_list list={0};
	ipcbus_writer writer={0};
	ipcbus_view value;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"entries");ipcbus_write_array_begin(&writer);
	for(size_t at=0;at<BOOTMENU_ENTRY_MAX+1U;at++){
		char id[16];
		snprintf(id,sizeof(id),"item%zu",at);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
		ipcbus_write_key(&writer,"parent");ipcbus_write_string(&writer,"");
		ipcbus_write_key(&writer,"title");ipcbus_write_string(&writer,id);
		ipcbus_write_key(&writer,"detail");ipcbus_write_string(&writer,"");
		ipcbus_write_key(&writer,"backend");ipcbus_write_string(&writer,"test");
		ipcbus_write_key(&writer,"badge");ipcbus_write_string(&writer,"");
		ipcbus_write_key(&writer,"icon");ipcbus_write_string(&writer,"");
		ipcbus_write_key(&writer,"version");ipcbus_write_string(&writer,"");
		ipcbus_write_key(&writer,"action");ipcbus_write_int(&writer,BOOTMENU_ACTION_EFI);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer,"order");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"hidden");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"next_id");ipcbus_write_string(&writer,"");
	ipcbus_write_map_end(&writer);
	value=ipcbus_view_root(writer.buf,writer.len,NULL);
	check(bootmenu_wire_read(value,NULL,&list)==0&&list.count==BOOTMENU_ENTRY_MAX,
		"wire truncates an entry list above the bound");
	ipcbus_writer_fini(&writer);
	bootmenu_list_clear(&list);
}

static void test_wire_rejects_truncation(void){
	bootmenu_list copy={0};
	ipcbus_writer writer={0};
	ipcbus_view value;
	char long_id[BOOTMENU_TEXT_MAX+2U];
	memset(long_id,'x',sizeof(long_id)-1U);
	long_id[sizeof(long_id)-1U]=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"entries");ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,long_id);
	ipcbus_write_key(&writer,"title");ipcbus_write_string(&writer,"Long");
	ipcbus_write_key(&writer,"detail");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"backend");ipcbus_write_string(&writer,"UEFI");
	ipcbus_write_key(&writer,"badge");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"icon");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"version");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"boot_number_valid");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"boot_number");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"bad");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"action");ipcbus_write_int(&writer,BOOTMENU_ACTION_EFI);
	ipcbus_write_map_end(&writer);ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer,"order");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"hidden");ipcbus_write_string(&writer,"");
	ipcbus_write_key(&writer,"next_id");ipcbus_write_string(&writer,"");
	ipcbus_write_map_end(&writer);
	value=ipcbus_view_root(writer.buf,writer.len,NULL);
	check(bootmenu_wire_read(value,NULL,&copy)==0&&!copy.count,
		"wire drops an entry whose ID would be truncated");
	ipcbus_writer_fini(&writer);
	bootmenu_list_clear(&copy);
}

static void test_wire_rejects_duplicate_ids(void){
	bootmenu_list list={0},copy={0};
	bootmenu_entry *entry;
	ipcbus_writer writer={0};
	ipcbus_view value;
	for(size_t at=0;at<2;at++){
		entry=bootmenu_list_add(&list);
		strlcpy(entry->id,"duplicate",sizeof(entry->id));
		entry->boot_number=(uint16_t)at;
		entry->boot_number_valid=true;
	}
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,1,&list);
	value=ipcbus_view_root(writer.buf,writer.len,NULL);
	check(bootmenu_wire_read(value,NULL,&copy)==0&&copy.count==1,
		"wire drops a duplicate entry ID without rejecting the list");
	ipcbus_writer_fini(&writer);
	bootmenu_list_clear(&copy);
	bootmenu_list_clear(&list);
}

static void test_wire_preserves_missing_boot_number(void){
	bootmenu_list source={0},copy={0};
	bootmenu_entry*entry=bootmenu_list_add(&source);
	ipcbus_writer writer={0};
	ipcbus_view value;
	if(!entry){check(false,"allocate continuation entry");return;}
	strlcpy(entry->id,BOOTMENU_ID_AUXILIARYOS,sizeof(entry->id));
	entry->action=BOOTMENU_ACTION_CONTINUE;
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,1,&source);
	value=ipcbus_view_root(writer.buf,writer.len,NULL);
	check(bootmenu_wire_read(value,NULL,&copy)==0&&copy.count==1&&
		!copy.entries[0].boot_number_valid&&
		copy.entries[0].action==BOOTMENU_ACTION_CONTINUE,
		"wire preserves a continuation without a firmware boot number");
	ipcbus_writer_fini(&writer);
	bootmenu_list_clear(&source);
	bootmenu_list_clear(&copy);
}

static void test_view_selection(void){
	bootmenu_list list={0};
	bootmenu_entry *entry;
	bootmenu_view_policy policy={.next_id="next"};
	size_t index=99;
	const char*ids[]={"default","next","fallback"};
	for(size_t at=0;at<3;at++){
		entry=bootmenu_list_add(&list);
		strlcpy(entry->id,ids[at],sizeof(entry->id));
	}
	list.entries[0].bad=true;
	check(bootmenu_view_select(false,NULL,0,"default",&policy,&list,&index)&&index==1,
		"unloaded policy selection keeps the one-shot item over the default");
	list.entries[1].bad=true;
	check(bootmenu_view_select(false,NULL,0,"default",&policy,&list,&index)&&index==2,
		"bad default and next items fall back to a usable item");
	list.entries[1].bad=false;
	check(bootmenu_view_select(true,"default",1,"default",&policy,&list,&index)&&index==0,
		"interactive selection survives a data update");
	check(bootmenu_view_select(true,NULL,2,"default",&policy,&list,&index)&&index==2,
		"keyboard and remote selections share the same index");
	bootmenu_list_clear(&list);
}

static void test_fallback_once(void){
	bootmenu_list list={0};
	bootmenu_entry *entry;
	size_t next=99;
	const char*ids[]={"bad","first","other-folder","second"};
	for(size_t at=0;at<4;at++){
		entry=bootmenu_list_add(&list);
		strlcpy(entry->id,ids[at],sizeof(entry->id));
		if(at==2)strlcpy(entry->parent,"folder2",sizeof(entry->parent));
		else strlcpy(entry->parent,"folder",sizeof(entry->parent));
	}
	list.entries[0].bad=true;
	check(bootmenu_view_fallback(&list,0,&next)&&next==1,"fallback advances one usable item");
	next=99;
	check(bootmenu_view_fallback(&list,1,&next)&&next==3,
		"fallback skips usable items hidden in another folder");
	next=99;
	check(bootmenu_view_fallback(&list,3,&next)&&next==1,"fallback wraps once among visible siblings");
	bootmenu_list_clear(&list);
}

static void test_fallback_single_usable(void){
	bootmenu_list list={0};
	bootmenu_entry*entry=bootmenu_list_add(&list);
	size_t next=99;
	strlcpy(entry->id,"only",sizeof(entry->id));
	check(!bootmenu_view_fallback(&list,0,&next),"a single usable item does not jump");
	bootmenu_list_clear(&list);
}

static void test_countdown_starts_after_entries(void){
	check(bootmenu_view_start_timeout(false,false,10),
		"timeout has a fallback before the first entries update");
	check(bootmenu_view_start_timeout(true,false,10),
		"timeout starts after the first entries update");
	check(!bootmenu_view_start_timeout(true,true,10),
		"interaction before the timeout suppresses automatic boot");
	check(!bootmenu_view_start_timeout(true,false,-1),
		"negative timeout waits for a choice");
}

static void test_fallback_policy(void){
	bootmenu_list list={0};
	bootmenu_entry*entry;
	const char*ids[]={"bad","next"};
	for(size_t at=0;at<2;at++){
		entry=bootmenu_list_add(&list);
		strlcpy(entry->id,ids[at],sizeof(entry->id));
	}
	list.entries[0].bad=true;
	check(bootmenu_view_default_index(&list,NULL,NULL)==1,
		"a bad default falls back to a usable item");
	list.entries[1].bad=true;
	check(bootmenu_view_default_index(&list,NULL,NULL)==0,
		"all bad items remain visible for error reporting");
	bootmenu_list_clear(&list);
}

static void test_policy_merge_keeps_explicit_next(void){
	bootmenu_view_policy target={.next_id="cli",.next_once=true,.next_cli=true};
	bootmenu_view_policy source={.next_id="conf",.next_once=true};
	bootmenu_view_policy defaults={.next_id="default"};
	bootmenu_view_policy_merge(&target,&source,&defaults);
	check(target.next_id&&!strcmp(target.next_id,"cli")&&target.next_once,
		"an explicit one-shot is not replaced by confd's stale one-shot");
	target=(bootmenu_view_policy){.next_id="cli",.next_once=true,.next_cli=true};
	source=(bootmenu_view_policy){.order="conf",.hidden="hidden"};
	defaults=(bootmenu_view_policy){.next_id="default"};
	bootmenu_view_policy_merge(&target,&source,&defaults);
	check(target.next_id&&!strcmp(target.next_id,"cli")&&target.next_once,
		"an explicit one-shot survives a data update without next_id");
	target=(bootmenu_view_policy){.order="cli-order",.hidden="cli-hidden"};
	source=(bootmenu_view_policy){.order="conf-order",.hidden="conf-hidden"};
	bootmenu_view_policy_merge(&target,&source,NULL);
	check(!strcmp(target.order,"cli-order")&&!strcmp(target.hidden,"cli-hidden"),
		"explicit command-line order and hidden policy stay highest priority");
}

static void test_bls_conf(void){
	static const char text[]=
		"\xef\xbb\xbf# comment\n"
		"title   Arch Linux  \n"
		"version 6.10.1-arch1\r\n"
		"machine-id 0123456789abcdef0123456789abcdef\n"
		"sort-key arch\n"
		"architecture aa64\n"
		"linux /vmlinuz-linux\n"
		"initrd /amd-ucode.img\n"
		"initrd /initramfs-linux.img\n"
		"options root=UUID=1234 rw\n"
		"options quiet\n"
		"devicetree /dtbs/board.dtb\n"
		"unknown-key whatever\n";
	bootmenu_bls_conf conf;
	check(bootmenu_bls_parse_conf(text,sizeof(text)-1U,&conf)==0,"a Type #1 entry parses");
	check(!strcmp(conf.title,"Arch Linux"),"the title loses its trailing spaces");
	check(!strcmp(conf.version,"6.10.1-arch1"),"a CRLF line ending is trimmed");
	check(!strcmp(conf.sort_key,"arch")&&!strcmp(conf.architecture,"aa64"),"sort-key and architecture parse");
	check(!strcmp(conf.linux_path,"/vmlinuz-linux")&&!conf.efi_path[0],"the linux key parses");
	check(conf.initrd_count==2&&!strcmp(conf.initrd[1],"/initramfs-linux.img"),"every initrd is kept in order");
	check(!strcmp(conf.options,"root=UUID=1234 rw quiet"),"repeated options are joined");
	check(conf.devicetree,"a devicetree key is noticed");
	check(bootmenu_bls_parse_conf("uki /EFI/Linux/x.efi\n",21,&conf)==0&&
		!strcmp(conf.efi_path,"/EFI/Linux/x.efi"),"the uki key names an EFI image");
}

static void test_os_release(void){
	static const char text[]=
		"NAME=\"Arch Linux\"\n"
		"PRETTY_NAME='Arch Linux ARM'\n"
		"ID=arch\n"
		"VERSION_ID=\"2026.10\\\"x\"\n"
		"# IMAGE_ID=ignored\n"
		"IMAGE_VERSION=7 \n";
	bootmenu_os_release release;
	check(bootmenu_os_release_parse(text,sizeof(text)-1U,&release)==0,"os-release parses");
	check(!strcmp(release.name,"Arch Linux")&&!strcmp(release.pretty_name,"Arch Linux ARM"),"quotes are removed");
	check(!strcmp(release.id,"arch"),"an unquoted value is kept");
	check(!strcmp(release.version_id,"2026.10\"x"),"a backslash escapes in double quotes");
	check(!release.image_id[0]&&!strcmp(release.image_version,"7"),"comments are skipped and values trimmed");
}

static void test_pe_section(void){
	uint8_t image[512]={0};
	size_t offset=0,length=0;
	image[0]='M',image[1]='Z',image[0x3c]=0x80;
	memcpy(image+0x80,"PE\0\0",4);
	image[0x80+6]=2;
	image[0x80+20]=0x10;
	memcpy(image+0x80+24+0x10,".linux",6);
	memcpy(image+0x80+24+0x10+40,".osrel",6);
	image[0x80+24+0x10+40+8]=0x20;
	image[0x80+24+0x10+40+12]=0x00,image[0x80+24+0x10+40+13]=0x02;
	image[0x80+24+0x10+40+16]=0x00,image[0x80+24+0x10+40+17]=0x02;
	image[0x80+24+0x10+40+20]=0x00,image[0x80+24+0x10+40+21]=0x04;
	check(
		bootmenu_pe_section(image,sizeof(image),".osrel",&offset,&length)==0&&offset==0x400&&length==0x20,
		"a section is found with its file offset and data size"
	);
	check(bootmenu_pe_section(image,sizeof(image),".linux",&offset,&length)==0,"the first section is found");
	check(bootmenu_pe_section(image,sizeof(image),".cmdline",&offset,&length)<0,"a missing section is reported");
	check(bootmenu_pe_section(image,sizeof(image),".osre",&offset,&length)<0,"a section name must match whole");
	image[0]='X';
	check(bootmenu_pe_section(image,sizeof(image),".osrel",&offset,&length)<0,"a file without MZ is not PE");
}

static void test_sort(void){
	static bootmenu_entry entries[5];
	memset(entries,0,sizeof(entries));
	strcpy(entries[0].id,"zzz-old"),strcpy(entries[0].sort_key,"arch"),strcpy(entries[0].version,"6.9");
	strcpy(entries[1].id,"aaa-new"),strcpy(entries[1].sort_key,"arch"),strcpy(entries[1].version,"6.10");
	strcpy(entries[2].id,"plain-1"),strcpy(entries[2].version,"1");
	strcpy(entries[3].id,"plain-2");
	strcpy(entries[4].id,"failed"),strcpy(entries[4].sort_key,"a"),entries[4].bad=true;
	bootmenu_sort_bls(entries,5);
	check(!strcmp(entries[0].id,"aaa-new")&&!strcmp(entries[1].id,"zzz-old"),"the newest version of a sort-key comes first");
	check(!strcmp(entries[2].id,"plain-2")&&!strcmp(entries[3].id,"plain-1"),"entries without sort-key follow, newest id first");
	check(!strcmp(entries[4].id,"failed"),"a failed boot-counted entry sorts last");
}

static void test_words(void){
	static bootmenu_entry entry;
	memset(&entry,0,sizeof(entry));
	check(bootmenu_entry_add_argument(&entry,"initrd=/a.img")==0,"an argument is added");
	check(bootmenu_entry_add_words(&entry,"  root=/dev/sda2 \t rw  quiet ")==0,"options are split into words");
	check(
		entry.arguments_size==sizeof("initrd=/a.img")+sizeof("root=/dev/sda2")+sizeof("rw")+sizeof("quiet")&&
		!strcmp(entry.arguments+sizeof("initrd=/a.img")+sizeof("root=/dev/sda2"),"rw"),
		"words keep their order, NUL-separated"
	);
}

static void test_boot_item(void){
	static boot_item item;
	memset(&item,0,sizeof(item));
	strcpy(item.id,"linux-1");
	strcpy(item.name,"Linux");
	item.mode=BOOT_ITEM_LINUX;
	check(boot_item_validate(&item)<0,"Linux items require an image");
	strcpy(item.extra.linux_data.kernel,"/boot/Image");
	check(boot_item_validate(&item)==0,"a Linux item accepts a kernel path");
	item.extra.linux_data.memory.base=0x1000;
	check(boot_item_validate(&item)<0,"a memory base without a size is refused");
	item.extra.linux_data.memory.size=0x1000;
	check(boot_item_validate(&item)==0,"a complete optional memory region is accepted");
	item.extra.linux_data.kernel_address.base=0x2000;
	check(boot_item_validate(&item)<0,"a partial custom region is refused even when disabled");
	item.extra.linux_data.kernel_address.base=0;
	item.extra.linux_data.memory.base=0;
	item.extra.linux_data.memory.size=0;
	strcpy(item.parent,item.id);
	check(boot_item_validate(&item)<0,"an item cannot be its own parent");
	item.parent[0]=0;
	strcpy(item.id,"../bad");
	check(boot_item_validate(&item)<0,"an item id cannot escape its config path");
	strcpy(item.id,"efi-1");
	memset(&item.extra,0,sizeof(item.extra));
	item.mode=BOOT_ITEM_EFI;
	check(boot_item_validate(&item)<0,"EFI items require a path or volume GUID");
	strcpy(item.extra.efi.path,"/EFI/BOOT/BOOTAA64.EFI");
	check(boot_item_validate(&item)==0,"an EFI item accepts a path");
	strcpy(item.extra.efi.firmware_volume_guid,"{12345678-1234-1234-1234-123456789abc}");
	check(boot_item_validate(&item)<0,"EFI paths and volume GUIDs are mutually exclusive");
	item.mode=BOOT_ITEM_UEFI_OPTION;
	check(boot_item_validate(&item)==0,"a firmware option item is accepted");
	item.mode=(boot_item_mode)99;
	check(boot_item_validate(&item)<0,"unknown boot item modes are rejected");
}

static void test_boot_item_codec(void){
	static boot_item item,decoded;
	ipcbus_value*value;
	memset(&item,0,sizeof(item));
	strcpy(item.id,"custom-linux");
	strcpy(item.name,"Custom Linux");
	strcpy(item.parent,"tools");
	item.enabled=true;
	item.shown=true;
	item.persist=true;
	item.mode=BOOT_ITEM_LINUX;
	strcpy(item.extra.linux_data.kernel,"/boot/Image");
	strcpy(item.extra.linux_data.initrd[0],"/boot/first.img");
	strcpy(item.extra.linux_data.initrd[1],"/boot/second.img");
	item.extra.linux_data.initrd_count=2;
	strcpy(item.extra.linux_data.dtbo[0],"/boot/overlay.dtbo");
	item.extra.linux_data.dtbo_count=1;
	strcpy(item.extra.linux_data.cmdline,"root=/dev/vda1 | console=ttyS0");
	item.extra.linux_data.memory.base=UINT64_C(0x8000000000000000);
	item.extra.linux_data.memory.size=0x1000;
	item.extra.linux_data.skip_dtb=true;
	value=boot_item_encode(&item);
	check(value&&boot_item_decode(&decoded,value)==0&&
		!strcmp(decoded.id,item.id)&&!strcmp(decoded.parent,item.parent)&&
		decoded.enabled&&decoded.shown&&decoded.persist&&
		decoded.extra.linux_data.initrd_count==2&&
		!strcmp(decoded.extra.linux_data.initrd[1],"/boot/second.img")&&
		decoded.extra.linux_data.dtbo_count==1&&
		!strcmp(decoded.extra.linux_data.cmdline,item.extra.linux_data.cmdline)&&
		decoded.extra.linux_data.memory.base==item.extra.linux_data.memory.base&&
		decoded.extra.linux_data.memory.size==item.extra.linux_data.memory.size&&
		decoded.extra.linux_data.skip_dtb,
		"structured Linux data preserves lists, regions and flags");
	if(value){
		check(ipcbus_value_set(value,"mode",ipcbus_value_int(99))==0&&
			boot_item_decode(&decoded,value)<0&&
			!strcmp(decoded.id,"custom-linux"),
			"a malformed item leaves the destination unchanged");
		ipcbus_value_free(value);
	}
	memset(&item.extra,0,sizeof(item.extra));
	item.mode=BOOT_ITEM_EFI;
	strcpy(item.extra.efi.path,"/EFI/BOOT/BOOTAA64.EFI");
	strcpy(item.extra.efi.options,"argument|with delimiter");
	item.extra.efi.options_widechar=true;
	value=boot_item_encode(&item);
	check(value&&boot_item_decode(&decoded,value)==0&&
		!strcmp(decoded.extra.efi.options,item.extra.efi.options)&&
		decoded.extra.efi.options_widechar,
		"structured EFI data preserves options and their encoding");
	ipcbus_value_free(value);
	item.mode=BOOT_ITEM_UEFI_OPTION;
	item.extra.uefi_option=UINT16_MAX;
	value=boot_item_encode(&item);
	check(value&&boot_item_decode(&decoded,value)==0&&
		decoded.extra.uefi_option==UINT16_MAX,
		"structured firmware options preserve the complete 16-bit value");
	ipcbus_value_free(value);
}

static void test_boot_item_form(void){
	static char paths[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX];
	boot_config_memory_region region={0};
	uint16_t option=0;
	size_t count=0;
	check(boot_item_parse_paths("/boot/first\n/boot/second",paths,&count)==0&&
		count==2&&!strcmp(paths[0],"/boot/first")&&!strcmp(paths[1],"/boot/second"),
		"the form preserves multiple paths and their order");
	check(boot_item_parse_paths("/boot/first\n\n/boot/third",paths,&count)<0&&
		count==2&&!strcmp(paths[1],"/boot/second"),
		"a blank path rejects the edit without changing the previous list");
	check(boot_item_parse_paths("1\n2\n3\n4\n5\n6\n7\n8\n9",paths,&count)<0&&
		errno==E2BIG&&count==2&&!strcmp(paths[1],"/boot/second"),
		"too many paths are rejected without truncation");
	check(boot_item_parse_region("0xffffffffffffe000","0x1000",&region)==0&&
		region.base==UINT64_C(0xffffffffffffe000)&&region.size==0x1000,
		"a memory region accepts bounded 64-bit hexadecimal values");
	check(boot_item_parse_region("0xffffffffffffffff","1",&region)<0&&
		errno==EOVERFLOW&&region.size==0x1000,
		"an overflowing memory region leaves the previous value intact");
	check(boot_item_parse_region_end("1000","3000",&region)==0&&
		region.base==0x1000&&region.size==0x2000,
		"a memory region can be defined by its end address");
	check(boot_item_parse_region_end("3000","1000",&region)<0&&
		region.base==0x1000&&region.size==0x2000,
		"an end before the base leaves the previous region intact");
	check(boot_item_parse_region_end("1000","1000",&region)<0&&
		region.base==0x1000&&region.size==0x2000,
		"an empty region leaves the previous region intact");
	check(boot_item_parse_region_end("1000","10000000000000000",&region)<0&&
		errno==EOVERFLOW&&region.size==0x2000,
		"an overflowing end address leaves the previous region intact");
	check(boot_item_parse_option("fF01",&option)==0&&option==0xff01&&
		boot_item_parse_option("+123",&option)<0&&option==0xff01,
		"a firmware option requires exactly four hexadecimal digits");
}

static void test_folder_wire(void){
	bootmenu_list source={0},received={0};
	bootmenu_entry*entry;
	ipcbus_writer writer;
	uint64_t generation=0;
	bool ok;
	entry=bootmenu_list_add(&source);
	if(!entry){check(false,"allocate folder entry");return;}
	strcpy(entry->id,"item:folder");entry->action=BOOTMENU_ACTION_FOLDER;
	entry=bootmenu_list_add(&source);
	if(!entry){bootmenu_list_clear(&source);check(false,"allocate child entry");return;}
	strcpy(entry->id,"item:child");strcpy(entry->parent,"item:folder");
	entry->action=BOOTMENU_ACTION_EFI;
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,17,&source);
	ok=!writer.error&&bootmenu_wire_read(ipcbus_view_root(writer.buf,writer.len,NULL),&generation,&received)==0;
	check(ok&&generation==17&&received.count==2&&
		received.entries[0].action==BOOTMENU_ACTION_FOLDER&&
		received.entries[1].action==BOOTMENU_ACTION_EFI&&
		!strcmp(received.entries[1].parent,"item:folder"),
		"folder hierarchy and actions survive the menu protocol");
	ipcbus_writer_fini(&writer);
	bootmenu_list_clear(&source);bootmenu_list_clear(&received);
}

int main(void){
	test_guid();
	test_version_compare();
	test_boot_counter();
	test_bls_ids_include_volume();
	test_view_policy();
	test_view_policy_duplicate_order();
	test_wire_policy();
	test_wire_bounds();
	test_wire_rejects_truncation();
	test_wire_rejects_duplicate_ids();
	test_wire_preserves_missing_boot_number();
	test_view_selection();
	test_fallback_once();
	test_fallback_single_usable();
	test_countdown_starts_after_entries();
	test_card_input_focus();
	test_fallback_policy();
	test_policy_merge_keeps_explicit_next();
	test_bls_conf();
	test_os_release();
	test_pe_section();
	test_sort();
	test_words();
	test_boot_item();
	test_boot_item_codec();
	test_boot_item_form();
	test_folder_wire();
	check(bootmenu_ui_selftest()==0,
		"bootmenu UI receives delayed entries and preserves fallback timeout");
	if(failures){
		printf("bootmenu selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("bootmenu selftest: all checks passed\n");
	return 0;
}

static void test_card_input_focus(void){
	bootmenu_list list={0};
	lv_group_t*group;
	lv_display_t*display;
	static lv_color32_t pixels[64*64];
	lv_obj_t*cards[3];
	int init_result;
	size_t selected=0,next;
	init_result=aux_lv_init();
	check(init_result==0,"LVGL initializes for card input tests");
	if(init_result<0){
		bootmenu_list_clear(&list);
		return;
	}
	display=lv_display_create(64,64);
	check(display!=NULL,"LVGL creates a software display for card tests");
	if(display){
		lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),
			LV_DISPLAY_RENDER_MODE_DIRECT);
		lv_display_set_flush_cb(display,test_flush_ready);
	}
	group=lv_group_create();
	for(size_t at=0;at<3;at++){
		bootmenu_entry*entry=bootmenu_list_add(&list);
		snprintf(entry->id,sizeof(entry->id),"item%zu",at);
		cards[at]=lv_obj_create(NULL);
		lv_group_add_obj(group,cards[at]);
	}
	lv_group_focus_obj(cards[0]);
	check(bootmenu_view_key(bootmenu_view_focus_key(LV_KEY_NEXT),selected,3,&next)&&next==1,
		"volume down maps to the boot card's next selection");
	selected=next;
	check(bootmenu_view_sync_focus(selected,cards,group,3)&&lv_group_get_focused(group)==cards[1],
		"remote selection and LVGL card focus stay synchronized");
	check(bootmenu_view_key(bootmenu_view_focus_key(LV_KEY_PREV),selected,3,&next)&&next==0,
		"volume up maps to the boot card's previous selection");
	selected=next;
	check(bootmenu_view_sync_focus(selected,cards,group,3)&&lv_group_get_focused(group)==cards[0],
		"keyboard, remote and touch selection share one state");
	for(size_t at=0;at<3;at++)lv_obj_delete(cards[at]);
	lv_group_delete(group);
	if(display)lv_display_delete(display);
	bootmenu_list_clear(&list);
}
