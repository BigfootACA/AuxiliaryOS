/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _TEST_OF_FIXTURE_H
#define _TEST_OF_FIXTURE_H
#include<kernel/fs/filesystem.h>
#include<stdio.h>

static int of_fixture_load(const char*name,fdt*out){
	char path[80];
	file*handle=NULL;
	size_t size,done;
	void*data=NULL;
	int r;
	snprintf(path,sizeof(path),"/fdt-shape/%s.dtb",name);
	if((r=file_open(NULL,&handle,path,FILE_READ)))return r;
	if((r=file_get_size(handle,&size)))goto done;
	if(size<sizeof(struct fdt_header)||size>2U*1024*1024){r=EINVAL;goto done;}
	if(!(data=malloc(size))){r=ENOMEM;goto done;}
	if((r=file_read(handle,data,size,&done)))goto done;
	if(done!=size||fdt_check_full(data,size)){r=EINVAL;goto done;}
	*out=data;data=NULL;
done:
	free(data);file_unref(handle);
	return r;
}
#endif
