/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../bootmenu-private.h"
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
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

int main(void){
	test_guid();
	test_version_compare();
	test_boot_counter();
	test_bls_conf();
	test_os_release();
	test_pe_section();
	test_sort();
	test_words();
	if(failures){
		printf("bootmenu selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("bootmenu selftest: all checks passed\n");
	return 0;
}
