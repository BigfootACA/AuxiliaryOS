/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<unistd.h>

static int image_viewer_posix_load(
	void*opaque,const char*path,uint8_t**data,size_t*length,size_t limit
){
	uint8_t*buffer;
	size_t used=0,capacity=limit<4096U?limit:4096U;
	int fd,saved=0;
	(void)opaque;
	if(!path||!path[0]||!data||!length||!limit){errno=EINVAL;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	if(!(buffer=malloc(capacity?:1U))){saved=errno;goto fail;}
	for(;;){
		ssize_t count;
		if(used==limit){
			uint8_t extra;
			do count=read(fd,&extra,1);while(count<0&&errno==EINTR);
			if(count<0){saved=errno;goto fail_buffer;}
			if(count){saved=EFBIG;goto fail_buffer;}
			break;
		}
		if(used==capacity){
			size_t next=capacity>limit/2U?limit:capacity*2U;
			uint8_t*grown;
			if(!(grown=realloc(buffer,next))){saved=errno;goto fail_buffer;}
			buffer=grown,capacity=next;
		}
		do count=read(fd,buffer+used,capacity-used);while(count<0&&errno==EINTR);
		if(count<0){saved=errno;goto fail_buffer;}
		if(!count)break;
		used+=(size_t)count;
	}
	if(close(fd)<0){saved=errno;free(buffer);errno=saved;return -1;}
	*data=buffer,*length=used;
	return 0;
fail_buffer:
	free(buffer);
fail:
	(void)close(fd);
	errno=saved?:EIO;
	return -1;
}

const gui_image_viewer_backend_ops*gui_image_viewer_posix_backend(void){
	static const gui_image_viewer_backend_ops backend={.load=image_viewer_posix_load};
	return &backend;
}
