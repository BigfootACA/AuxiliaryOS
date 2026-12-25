/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../text-editor-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>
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

/* A file of the user in a directory that takes no other. */
static bool saves_as_user(const char*path){
	pid_t child;
	int status;
	if(chown(path,1000,1000)<0)return false;
	if(!(child=fork())){
		if(setgid(1000)<0||setuid(1000)<0)_exit(2);
		_exit(text_editor_atomic_save(NULL,path,"longer",6)<0||
			text_editor_atomic_save(NULL,path,"less",4)<0);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

/* Uses up the room first and then the inodes, so that no other file can be made. */
static bool fill(const char*directory){
	static const char zero[4096];
	char path[128];
	int fd=-1,room=1;
	for(unsigned i=0;i<4096;i++){
		snprintf(path,sizeof(path),"%s/fill-%u",directory,i);
		if((fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600))<0)return errno==ENOSPC;
		while(room&&write(fd,zero,sizeof(zero))>0);
		room=0;
		(void)close(fd);
	}
	return false;
}

/* tmpfs has no hard links, so the test has an ext4 disk of few inodes. */
static void text_editor_disk_selftest(const char*directory){
	static char longer[65536];
	char file[128],hard[128];
	memset(longer,'x',sizeof(longer));
	snprintf(file,sizeof(file),"%s/file",directory);
	snprintf(hard,sizeof(hard),"%s/hard",directory);
	if(mount("/dev/vda",directory,"ext4",0,"rw")<0){
		text_editor_test_check(false,"mount the ext4 disk of the test");
		return;
	}
	text_editor_test_check(text_editor_atomic_save(NULL,file,"one",3)==0&&link(file,hard)==0&&
		text_editor_atomic_save(NULL,file,"three",5)==0&&holds(file,"three")&&holds(hard,"three"),
		"the other name of a hard link gets the new content");
	text_editor_test_check(fill(directory),"fill the disk");
	text_editor_test_check(text_editor_atomic_save(NULL,file,longer,sizeof(longer))<0&&errno==ENOSPC&&
		holds(hard,"three"),"a hard link keeps its content when the disk is full");
	text_editor_test_check(unlink(hard)==0&&
		text_editor_atomic_save(NULL,file,longer,sizeof(longer))<0&&errno==ENOSPC&&holds(file,"three"),
		"a file keeps its content when the disk has no room for another");
	text_editor_test_check(text_editor_atomic_save(NULL,file,"two",3)==0&&holds(file,"two"),
		"what fits is saved where no other file can be made");
	text_editor_test_check(umount(directory)==0,"unmount the ext4 disk of the test");
}

void text_editor_save_selftest(void){
	char directory[]="/tmp/text-editor-save-XXXXXX";
	char file[128],symbolic[128],missing[128],dangling[128];
	struct stat info;
	if(!mkdtemp(directory)){
		text_editor_test_check(false,"a directory to save in");
		return;
	}
	snprintf(file,sizeof(file),"%s/file",directory);
	snprintf(symbolic,sizeof(symbolic),"%s/symbolic",directory);
	snprintf(missing,sizeof(missing),"%s/missing",directory);
	snprintf(dangling,sizeof(dangling),"%s/dangling",directory);
	text_editor_test_check(text_editor_atomic_save(NULL,file,"one",3)==0&&holds(file,"one"),
		"a new file is created");
	text_editor_test_check(chmod(file,0640)==0&&symlink("file",symbolic)==0&&
		text_editor_atomic_save(NULL,symbolic,"two",3)==0&&holds(file,"two")&&
		lstat(symbolic,&info)==0&&S_ISLNK(info.st_mode)&&
		stat(file,&info)==0&&(info.st_mode&07777)==0640,
		"saving through a link keeps the link and the mode");
	text_editor_test_check(chmod(directory,0755)==0&&saves_as_user(file)&&holds(file,"less"),
		"a file is saved in a directory that takes no other");
	text_editor_test_check(symlink("missing",dangling)==0&&
		text_editor_atomic_save(NULL,dangling,"four",4)==0&&holds(missing,"four")&&
		lstat(dangling,&info)==0&&S_ISLNK(info.st_mode),
		"a dangling link gets its file");
	(void)unlink(dangling);
	(void)unlink(missing);
	(void)unlink(symbolic);
	(void)unlink(file);
	text_editor_disk_selftest(directory);
	text_editor_test_check(rmdir(directory)==0,"no temporary file is left");
}
