/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../file-manager-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/un.h>
#include<unistd.h>

static int file_manager_posix_test_path(
	const char*parent,const char*name,char*path,size_t length
){
	int written=snprintf(path,length,"%s/%s",parent,name);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static void file_manager_posix_cleanup(
	const gui_file_manager_backend_ops*backend,const char*root
){
	struct stat status;
	if(lstat(root,&status)==0)
		(void)backend->remove_path(NULL,root,GUI_FILE_MANAGER_ENTRY_DIRECTORY);
}

static void file_manager_posix_copy_cleanup_test(void){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	char root[128],source[160],nested[192],unsupported[224],destination[160];
	struct sockaddr_un address={.sun_family=AF_UNIX};
	struct stat status;
	int copy_error=0,unsupported_socket=-1;
	bool root_created=false,setup=false,removed=false;
	snprintf(root,sizeof(root),".file-manager-copy-selftest-%ld",(long)getpid());
	if(mkdir(root,0700)<0)goto out;
	root_created=true;
	if(file_manager_posix_test_path(root,"source",source,sizeof(source))<0||
		file_manager_posix_test_path(root,"destination",destination,sizeof(destination))<0||
		mkdir(source,0700)<0||
		file_manager_posix_test_path(source,"nested",nested,sizeof(nested))<0||
		mkdir(nested,0700)<0||
		file_manager_posix_test_path(
			nested,"unsupported-socket",unsupported,sizeof(unsupported)
		)<0||strlen(unsupported)>=sizeof(address.sun_path))goto out;
	strcpy(address.sun_path,unsupported);
	if((unsupported_socket=socket(AF_UNIX,SOCK_STREAM,0))<0||
		bind(unsupported_socket,(const struct sockaddr*)&address,sizeof(address))<0)goto out;
	setup=true;
	if(backend->copy_path(
		NULL,source,destination,GUI_FILE_MANAGER_ENTRY_DIRECTORY
	)<0)copy_error=errno;
	errno=0;
	removed=lstat(destination,&status)<0&&errno==ENOENT;
out:
	file_manager_test_check(setup,
		"POSIX copy rollback fixture creates a nested unsupported entry");
	file_manager_test_check(setup&&copy_error==EOPNOTSUPP,
		"recursive POSIX copy reports an unsupported nested entry");
	file_manager_test_check(setup&&removed,
		"failed recursive POSIX copy removes the complete partial destination");
	if(unsupported_socket>=0)close(unsupported_socket);
	if(root_created)file_manager_posix_cleanup(backend,root);
}

static void file_manager_posix_deep_tree_test(void){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	char root[128],source_root[160],destination_root[160];
	char*source=malloc(GUI_FILE_MANAGER_PATH_MAX);
	char*destination=malloc(GUI_FILE_MANAGER_PATH_MAX);
	struct stat status;
	size_t source_length,destination_length;
	bool allocated=source&&destination,setup=false,copied=false,removed=false;
	snprintf(root,sizeof(root),".file-manager-depth-selftest-%ld",(long)getpid());
	if(!allocated||mkdir(root,0700)<0)goto out;
	if(file_manager_posix_test_path(root,"source",source_root,sizeof(source_root))<0||
		file_manager_posix_test_path(
			root,"destination",destination_root,sizeof(destination_root)
		)<0||mkdir(source_root,0700)<0)goto out;
	strcpy(source,source_root),source_length=strlen(source);
	for(unsigned depth=0;depth<80U;depth++){
		if(source_length>GUI_FILE_MANAGER_PATH_MAX-sizeof("/d"))goto out;
		memcpy(source+source_length,"/d",sizeof("/d"));
		source_length+=sizeof("/d")-1U;
		if(mkdir(source,0700)<0)goto out;
	}
	setup=true;
	if(backend->copy_path(
		NULL,source_root,destination_root,GUI_FILE_MANAGER_ENTRY_DIRECTORY
	)<0)goto out;
	strcpy(destination,destination_root),destination_length=strlen(destination);
	for(unsigned depth=0;depth<80U;depth++){
		memcpy(destination+destination_length,"/d",sizeof("/d"));
		destination_length+=sizeof("/d")-1U;
	}
	copied=lstat(destination,&status)==0&&S_ISDIR(status.st_mode);
	if(backend->remove_path(
		NULL,source_root,GUI_FILE_MANAGER_ENTRY_DIRECTORY
	)<0||backend->remove_path(
		NULL,destination_root,GUI_FILE_MANAGER_ENTRY_DIRECTORY
	)<0)goto out;
	errno=0;
	removed=lstat(source_root,&status)<0&&errno==ENOENT;
	errno=0;
	removed=removed&&lstat(destination_root,&status)<0&&errno==ENOENT;
out:
	file_manager_test_check(allocated&&setup,
		"POSIX deep-tree fixture creates a hierarchy beyond the former recursion limit");
	file_manager_test_check(setup&&copied,
		"POSIX directory copy preserves a hierarchy deeper than 64 levels");
	file_manager_test_check(setup&&removed,
		"POSIX directory removal handles a hierarchy deeper than 64 levels");
	file_manager_posix_cleanup(backend,root);
	free(source),free(destination);
}

static int file_manager_posix_test_write(const char*path,const char*text){
	size_t length=strlen(text);
	int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	bool written;
	if(fd<0)return -1;
	written=write(fd,text,length)==(ssize_t)length;
	return close(fd)==0&&written?0:-1;
}

static bool file_manager_posix_test_holds(const char*path,const char*text){
	char buffer[32];
	size_t length=strlen(text);
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t count;
	if(fd<0)return false;
	count=read(fd,buffer,sizeof(buffer));
	close(fd);
	return count==(ssize_t)length&&!memcmp(buffer,text,length);
}

static unsigned file_manager_rename_step,file_manager_rename_failures;

/* Fails the steps whose bit is set in file_manager_rename_failures. */
static int file_manager_rename_failing(const char*source,const char*destination){
	if(file_manager_rename_failures&(1U<<file_manager_rename_step++)){errno=EIO;return -1;}
	return rename(source,destination);
}

static void file_manager_posix_rename_test(void){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	static char left[GUI_FILE_MANAGER_PATH_MAX];
	char root[128],source[160],other[160],folder[160],moved[192],recased[160],empty[160];
	struct stat status;
	bool root_created=false,setup=false;
	int renamed,rename_error;
	snprintf(root,sizeof(root),".file-manager-rename-selftest-%ld",(long)getpid());
	if(mkdir(root,0700)<0)goto out;
	root_created=true;
	if(file_manager_posix_test_path(root,"source",source,sizeof(source))<0||
		file_manager_posix_test_path(root,"other",other,sizeof(other))<0||
		file_manager_posix_test_path(root,"folder",folder,sizeof(folder))<0||
		file_manager_posix_test_path(folder,"source",moved,sizeof(moved))<0||
		file_manager_posix_test_path(root,"SOURCE",recased,sizeof(recased))<0||
		file_manager_posix_test_path(root,"empty",empty,sizeof(empty))<0||
		mkdir(folder,0700)<0||mkdir(empty,0700)<0||
		file_manager_posix_test_write(source,"source data")<0||
		file_manager_posix_test_write(other,"other data")<0||
		file_manager_posix_test_write(moved,"moved data")<0)goto out;
	setup=true;
out:
	file_manager_test_check(setup,"POSIX rename fixture creates files with clashing names");
	if(!setup)goto cleanup;
	errno=0;
	left[0]=0;
	renamed=backend->rename_path(NULL,source,other,left),rename_error=errno;
	file_manager_test_check(renamed<0&&rename_error==EEXIST&&!left[0]&&
		file_manager_posix_test_holds(source,"source data")&&
		file_manager_posix_test_holds(other,"other data"),
		"POSIX rename onto a taken name fails and changes neither file");
	errno=0;
	renamed=backend->rename_path(NULL,source,moved,left),rename_error=errno;
	file_manager_test_check(renamed<0&&rename_error==EEXIST&&
		file_manager_posix_test_holds(source,"source data")&&
		file_manager_posix_test_holds(moved,"moved data"),
		"POSIX move onto a taken name fails and changes neither file");
	errno=0;
	renamed=backend->rename_path(NULL,folder,empty,left),rename_error=errno;
	file_manager_test_check(renamed<0&&rename_error==EEXIST&&
		lstat(empty,&status)==0&&file_manager_posix_test_holds(moved,"moved data"),
		"POSIX rename does not replace an empty directory");
	file_manager_test_check(backend->rename_path(NULL,source,source,left)==0&&
		file_manager_posix_test_holds(source,"source data"),
		"POSIX rename to the same path succeeds and keeps the file");
	file_manager_rename_step=0,file_manager_rename_failures=1U<<1U,errno=0;
	renamed=file_manager_posix_rename_aside(
		source,recased,left,sizeof(left),file_manager_rename_failing
	),rename_error=errno;
	file_manager_test_check(renamed<0&&rename_error==EIO&&!left[0]&&
		file_manager_posix_test_holds(source,"source data"),
		"a case-only rename that fails half way restores the name");
	file_manager_rename_step=0,file_manager_rename_failures=1U<<1U|1U<<2U,errno=0;
	renamed=file_manager_posix_rename_aside(
		source,recased,left,sizeof(left),file_manager_rename_failing
	),rename_error=errno;
	file_manager_test_check(renamed<0&&rename_error==EIO&&left[0]&&
		lstat(source,&status)<0&&file_manager_posix_test_holds(left,"source data")&&
		rename(left,source)==0,
		"a case-only rename that cannot be undone tells where the file is");
	file_manager_test_check(backend->rename_path(NULL,source,recased,left)==0&&
		file_manager_posix_test_holds(recased,"source data"),
		"POSIX rename changes only the case of a name");
	file_manager_test_check(unlink(moved)==0&&backend->rename_path(NULL,recased,moved,left)==0&&
		lstat(recased,&status)<0&&file_manager_posix_test_holds(moved,"source data"),
		"POSIX move onto a free name moves the file");
cleanup:
	if(root_created)file_manager_posix_cleanup(backend,root);
}

void file_manager_posix_selftest(void){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	errno=0;
	file_manager_test_check(backend->run_action(
		NULL,"",(gui_file_manager_backend_action)99
	)<0&&errno==EINVAL,
		"POSIX actions reject an unknown request without launching a program");
	file_manager_posix_copy_cleanup_test();
	file_manager_posix_deep_tree_test();
	file_manager_posix_rename_test();
}
