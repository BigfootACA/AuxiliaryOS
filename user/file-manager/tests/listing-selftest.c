/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include"../listing.h"
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

static void listing_test_file(const char*root,const char*name,const char*data){
	char path[PATH_MAX];
	int fd;
	snprintf(path,sizeof(path),"%s/%s",root,name);
	if((fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)return;
	(void)!write(fd,data,strlen(data));
	close(fd);
}

static bool listing_test_name(const file_manager_listing*listing,size_t index,const char*name){
	return index<listing->count&&!strcmp(listing->items[index].entry.name,name);
}

static bool listing_test_stop(void*opaque){
	(void)opaque;
	return true;
}

void file_manager_listing_selftest(void){
	const gui_file_manager_backend_ops*backend=gui_file_manager_posix_backend();
	file_manager_listing listing,next;
	char current[PATH_MAX/4],root[PATH_MAX/2],path[PATH_MAX];
	int result;
	file_manager_listing_init(&listing);
	file_manager_listing_init(&next);
	if(!getcwd(current,sizeof(current)))current[0]=0;
	snprintf(root,sizeof(root),"%s/.file-manager-listing-selftest-%ld",
		strcmp(current,"/")?current:"",(long)getpid());
	snprintf(path,sizeof(path),"%s/sub",root);
	if(mkdir(root,0700)<0||mkdir(path,0700)<0){
		file_manager_test_check(false,"listing fixture directory is created");
		return;
	}
	listing_test_file(root,"b.txt","bbb");
	listing_test_file(root,"A.txt","a");
	listing_test_file(root,".hidden","");
	listing_test_file(root,"sub/needle","");

	file_manager_test_check(!file_manager_listing_load(&listing,backend,root,false,100)&&listing.count==3,
		"a listing leaves hidden entries out");
	file_manager_test_check(!file_manager_listing_load(&listing,backend,root,true,100)&&listing.count==4,
		"a listing includes hidden entries on request");
	(void)file_manager_listing_load(&listing,backend,root,false,100);
	(void)file_manager_listing_sort(&listing,GUI_FILE_MANAGER_SORT_NAME,GUI_FILE_MANAGER_SORT_ASCENDING);
	file_manager_test_check(listing_test_name(&listing,0,"sub")&&listing_test_name(&listing,1,"A.txt")&&
		listing_test_name(&listing,2,"b.txt"),"names sort without case, directories first");

	(void)file_manager_listing_select(&listing,1,GUI_FILE_MANAGER_SELECT_TOGGLE);
	(void)file_manager_listing_sort(&listing,GUI_FILE_MANAGER_SORT_SIZE,GUI_FILE_MANAGER_SORT_DESCENDING);
	file_manager_test_check(listing_test_name(&listing,2,"A.txt")&&listing.items[2].entry.selected&&
		listing.cursor==2&&listing.selected_count==1,"sorting keeps the selection and the cursor");
	(void)file_manager_listing_load(&next,backend,root,false,100);
	file_manager_test_check(!file_manager_listing_carry(&next,&listing)&&next.selected_count==1&&
		next.cursor<next.count&&!strcmp(next.items[next.cursor].entry.name,"A.txt"),
		"reading a directory again keeps the selection by name");
	(void)file_manager_listing_select_all(&next);
	(void)file_manager_listing_select_all(&next);
	file_manager_test_check(next.selected_count==next.count,"select all selects every entry once");
	snprintf(path,sizeof(path),"%s/b.txt",root);
	result=(int)file_manager_listing_find(&next,path);
	file_manager_test_check(result>=0&&listing_test_name(&next,(size_t)result,"b.txt"),"an entry is found by path");

	file_manager_test_check(!file_manager_listing_search(&listing,backend,root,"NEEDLE",true,100,NULL,NULL)&&
		listing.count==1&&!file_manager_listing_path(&listing,0,path,sizeof(path))&&
		strstr(path,"/sub/needle"),"search finds names below, without case");
	file_manager_test_check(!file_manager_listing_search(&listing,backend,root,"",true,1,NULL,NULL)&&
		listing.count==1&&listing.truncated,"search stops at its limit");
	errno=0;
	result=file_manager_listing_search(&listing,backend,root,"a",true,100,listing_test_stop,NULL);
	file_manager_test_check(result<0&&errno==ECANCELED&&!listing.count,"a search can be cancelled");

	file_manager_listing_release(&listing);
	file_manager_listing_release(&next);
	(void)backend->remove_path(NULL,root,GUI_FILE_MANAGER_ENTRY_DIRECTORY);
}
