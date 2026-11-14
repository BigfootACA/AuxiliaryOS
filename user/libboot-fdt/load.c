/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<boot-fdt.h>
#include<libfdt.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<sys/stat.h>
#include<unistd.h>

static int read_full(int descriptor,void*data,size_t size){
	size_t used=0;
	while(used<size){
		ssize_t count=read(descriptor,(unsigned char*)data+used,size-used);
		if(count<0){
			if(errno==EINTR)continue;
			return errno;
		}
		if(!count)return EIO;
		used+=(size_t)count;
	}
	return 0;
}

int boot_fdt_load_file(const char*path,void**out,size_t*out_size){
	struct stat status;
	void*data;
	size_t size;
	int descriptor,error;
	if(!path||!path[0]||!out||!out_size)return EINVAL;
	*out=NULL;
	*out_size=0;
	if((descriptor=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC))<0)return errno;
	if(fstat(descriptor,&status)){
		error=errno;
		close(descriptor);
		return error;
	}
	size=(size_t)status.st_size;
	if(!S_ISREG(status.st_mode)||size<sizeof(struct fdt_header)||size>BOOT_FDT_MAX_SIZE){
		close(descriptor);
		return EINVAL;
	}
	if(!(data=malloc(size))){
		close(descriptor);
		return ENOMEM;
	}
	if((error=read_full(descriptor,data,size))){
		close(descriptor);
		free(data);
		return error;
	}
	close(descriptor);
	if(fdt_check_full(data,size)||fdt_totalsize(data)!=size){
		free(data);
		return EINVAL;
	}
	*out=data;
	*out_size=size;
	return 0;
}
