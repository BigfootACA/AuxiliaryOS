/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../mount-manager-private.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

#define TEST_PATH "/tmp/mount-manager-filesystems"

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_filter(void){
	static struct toolbox_mount_info device,virtual;
	memset(&device,0,sizeof(device)),memset(&virtual,0,sizeof(virtual));
	strlcpy(device.source,"/dev/sda1",sizeof(device.source));
	strlcpy(virtual.source,"proc",sizeof(virtual.source));
	check(mount_manager_entry_visible(&device,false)&&
		!mount_manager_entry_visible(&virtual,false)&&
		mount_manager_entry_visible(&virtual,true)&&
		!mount_manager_entry_visible(NULL,true),
		"the default view keeps device mounts and Show all keeps every mount");
}

static void test_options(void){
	unsigned long flags=0;
	char data[128];
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"rw,noatime,data=journal"
	)==0&&(flags&MS_RDONLY)==0&&(flags&MS_NOATIME)&&
		!strcmp(data,"data=journal"),
		"generic mount options become flags and filesystem options stay data");
	check(mount_manager_parse_options(
		&flags,data,sizeof(data),"ro,nosuid,nodev,noexec"
	)==0&&(flags&(MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC))==
		(MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC)&&!data[0],
		"read-only and permission flags are parsed together");
}

static void test_validation(void){
	check(mount_manager_validate("/dev/sda1","/mnt", "ext4")==0&&
		mount_manager_validate("", "/mnt","ext4")<0&&
		mount_manager_validate("/dev/sda1","mnt","ext4")<0&&
		mount_manager_validate("/dev/sda1","/mnt/../etc","ext4")<0&&
		mount_manager_validate("/dev/sda1","/mnt/..","ext4")<0&&
		mount_manager_unmount("mnt")<0&&mount_manager_unmount(NULL)<0,
		"mount requests need a source and an absolute, non-traversing target");
}

static void test_filesystems(void){
	static const char contents[]=
		"nodev\tsysfs\nnodev\ttmpfs\n\text4\n\text3\n\tvfat\n\text4\n";
	char names[8][MOUNT_MANAGER_FILESYSTEM_MAX];
	FILE*file=fopen(TEST_PATH,"w");
	int count;
	check(file!=NULL,"the filesystem fixture opens");
	if(!file)return;
	check(fwrite(contents,1,sizeof(contents)-1,file)==sizeof(contents)-1,
		"the filesystem fixture is written");
	fclose(file);
	count=mount_manager_filesystems(TEST_PATH,names,8);
	check(count==3&&!strcmp(names[0],"ext4")&&!strcmp(names[1],"ext3")&&
		!strcmp(names[2],"vfat"),
		"filesystem types skip nodev entries and duplicates");
	unlink(TEST_PATH);
}

int main(void){
	test_filter();
	test_options();
	test_validation();
	test_filesystems();
	if(failures){
		printf("mount-manager selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("mount-manager selftest: all checks passed");
	return 0;
}
