/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static bool holds(const char*path,const char*text){
	char buffer[64];
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t count;
	if(fd<0)return false;
	count=read(fd,buffer,sizeof(buffer));
	(void)close(fd);
	return count==(ssize_t)strlen(text)&&!memcmp(buffer,text,(size_t)count);
}

void text_editor_save_selftest(void){
	char directory[]="/tmp/text-editor-save-XXXXXX";
	char file[128],symbolic[128],hard[128],missing[128],dangling[128];
	struct stat info;
	if(!mkdtemp(directory)){
		text_editor_test_check(false,"a directory to save in");
		return;
	}
	snprintf(file,sizeof(file),"%s/file",directory);
	snprintf(symbolic,sizeof(symbolic),"%s/symbolic",directory);
	snprintf(hard,sizeof(hard),"%s/hard",directory);
	snprintf(missing,sizeof(missing),"%s/missing",directory);
	snprintf(dangling,sizeof(dangling),"%s/dangling",directory);
	text_editor_test_check(text_editor_atomic_save(NULL,file,"one",3)==0&&holds(file,"one"),
		"a new file is created");
	text_editor_test_check(chmod(file,0640)==0&&symlink("file",symbolic)==0&&
		text_editor_atomic_save(NULL,symbolic,"two",3)==0&&holds(file,"two")&&
		lstat(symbolic,&info)==0&&S_ISLNK(info.st_mode)&&
		stat(file,&info)==0&&(info.st_mode&07777)==0640,
		"saving through a link keeps the link and the mode");
	if(link(file,hard)<0&&errno==ENOSYS)puts("SKIP: /tmp has no hard links");
	else text_editor_test_check(
		text_editor_atomic_save(NULL,file,"three",5)==0&&holds(hard,"three"),
		"the other name of a hard link gets the new content");
	text_editor_test_check(symlink("missing",dangling)==0&&
		text_editor_atomic_save(NULL,dangling,"four",4)==0&&holds(missing,"four")&&
		lstat(dangling,&info)==0&&S_ISLNK(info.st_mode),
		"a dangling link gets its file");
	(void)unlink(dangling);
	(void)unlink(missing);
	(void)unlink(hard);
	(void)unlink(symbolic);
	(void)unlink(file);
	text_editor_test_check(rmdir(directory)==0,"no temporary file is left");
}
