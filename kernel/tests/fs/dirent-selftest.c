/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../fs/core/fs.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<string.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static unsigned readdir_test_mode;

static int invalid_readdir(file*fo,size_t index,char*name,size_t len,file_dirent_info*info){
	(void)fo;(void)index;
	if(readdir_test_mode==4)info->ino=42,info->type=FILE_DT_DIR;
	if(readdir_test_mode==5)info->type=255;
	if(readdir_test_mode==0||readdir_test_mode>=4)strlcpy(name,"valid",len);
	else if(readdir_test_mode==1)strlcpy(name,"bad/name",len);
	else if(readdir_test_mode==2)name[0]=0;
	else memset(name,'x',len);
	return 0;
}

static int selftest(void){
	fs_driver driver={.name="readdir-test",.fs_readdir=invalid_readdir};
	filesystem*fs=filesystem_new();
	file*fo=file_new();
	char name[FILE_NAME_MAX];
	file_dirent_info info;
	size_t pos=0;
	passed=failed=0;
	if(!fs||!fo){
		check(false,"readdir validation: allocate fixture");
		if(fo)file_unref(fo);
		if(fs)filesystem_unref(fs);
		return EIO;
	}
	fs->drv=&driver;
	fs->anonymous=true;
	fo->fs=filesystem_ref(fs);
	fo->type=FILE_FOLDER;
	readdir_test_mode=0;
	check(file_readdir(fo,&pos,name,sizeof(name))==0&&!strcmp(name,"valid")&&pos==1,
		"a valid directory entry is returned and moves the position");
	readdir_test_mode=1;
	check(file_readdir(fo,&pos,name,sizeof(name))==EIO&&pos==1,
		"a directory entry containing a slash is rejected");
	readdir_test_mode=2;
	check(file_readdir(fo,&pos,name,sizeof(name))==EIO,
		"an empty directory entry is rejected");
	readdir_test_mode=3;
	check(file_readdir(fo,&pos,name,sizeof(name))==EIO,
		"an unterminated directory entry is rejected");
	readdir_test_mode=4;
	check(!file_readdir_info(fo,7,name,sizeof(name),&info)&&info.ino==42&&info.type==FILE_DT_DIR,
		"directory metadata carries inode and type");
	readdir_test_mode=0;
	check(!file_readdir_info(fo,7,name,sizeof(name),&info)&&!info.ino&&info.type==FILE_DT_UNKNOWN,
		"zero inode is preserved and metadata is cleared between calls");
	readdir_test_mode=5;
	check(!file_readdir_info(fo,0,name,sizeof(name),&info)&&info.type==FILE_DT_UNKNOWN,
		"invalid directory entry type becomes unknown");
	file_unref(fo);
	filesystem_unref(fs);
	log_info("dirent selftest done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dirent_validation,"dirent-validation",
	"VFS directory entry validation",selftest,SELFTEST_DEFAULT);
