/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"

int ktool_kexec_read(const char*path,void**bytes,size_t*length){
	*bytes=NULL;
	*length=0;
	int descriptor=open(path,O_RDONLY|O_CLOEXEC);
	if(descriptor<0)return -1;
	size_t capacity=4096,used=0;
	uint8_t*data=malloc(capacity+1);
	if(!data){
		close(descriptor);
		errno=ENOMEM;
		return -1;
	}
	for(;;){
		if(used==capacity){
			if(capacity>(SIZE_MAX-1)/2){
				errno=EFBIG;
				break;
			}
			size_t next=capacity*2;
			void*replacement=realloc(data,next+1);
			if(!replacement){
				errno=ENOMEM;
				break;
			}
			data=replacement;
			capacity=next;
		}
		ssize_t count=read(descriptor,data+used,MIN(capacity-used,(size_t)65536));
		if(count<0){
			if(errno==EINTR)continue;
			break;
		}
		if(!count){
			close(descriptor);
			data[used]=0;
			*bytes=data;
			*length=used;
			return 0;
		}
		used+=(size_t)count;
	}
	int error=errno;
	close(descriptor);
	free(data);
	errno=error;
	return -1;
}
