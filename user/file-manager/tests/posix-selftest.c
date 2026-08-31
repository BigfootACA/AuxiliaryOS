/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<gui/file-manager.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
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
	struct stat status;
	int copy_error=0;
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
			nested,"unsupported-fifo",unsupported,sizeof(unsupported)
		)<0||mknod(unsupported,S_IFIFO|0600,0)<0)goto out;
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
	if(root_created)file_manager_posix_cleanup(backend,root);
}

void file_manager_posix_selftest(void){
	file_manager_posix_copy_cleanup_test();
}
