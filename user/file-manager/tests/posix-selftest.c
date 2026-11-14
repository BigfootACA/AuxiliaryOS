/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<gui/file-manager.h>
#include<errno.h>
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

void file_manager_posix_selftest(void){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	errno=0;
	file_manager_test_check(backend->run_action(
		NULL,"",(gui_file_manager_backend_action)99
	)<0&&errno==EINVAL,
		"POSIX actions reject an unknown request without launching a program");
	file_manager_posix_copy_cleanup_test();
	file_manager_posix_deep_tree_test();
}
