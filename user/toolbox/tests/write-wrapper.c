/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<unistd.h>

static int wrapped_fd=-1;
static unsigned wrapped_calls;

ssize_t __real_write(int fd,const void*buffer,size_t length);

void toolbox_write_wrap_start(int fd){
	wrapped_fd=fd;
	wrapped_calls=0;
}

unsigned toolbox_write_wrap_calls(void){return wrapped_calls;}

ssize_t __wrap_write(int fd,const void*buffer,size_t length){
	if(fd!=wrapped_fd)return __real_write(fd,buffer,length);
	if(++wrapped_calls==1){
		ssize_t written=__real_write(fd,buffer,length>1?1:length);
		return written<0?written:1;
	}
	if(wrapped_calls==2){errno=EAGAIN;return -1;}
	return __real_write(fd,buffer,length);
}
