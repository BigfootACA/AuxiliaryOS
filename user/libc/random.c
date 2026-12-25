/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Linux getrandom(2) and getentropy(3) wrappers. */

#include<defines.h>
#include<stddef.h>
#include<errno.h>
#include<syscall.h>
#include<sys/random.h>

#if defined(__arm__)
#define SYS_getrandom 384
#elif defined(__x86_64__)
#define SYS_getrandom 318
#else
#define SYS_getrandom 278
#endif

ssize_t getrandom(void*buffer,size_t length,unsigned flags){
	intn_t r=syscall(SYS_getrandom,(uintn_t)buffer,(uintn_t)length,(uintn_t)flags);
	if(r<0){errno=(int)-r;return -1;}
	return (ssize_t)r;
}

int getentropy(void*buffer,size_t length){
	uint8_t*at=buffer;
	size_t done=0;
	ssize_t r;
	if(length>256){errno=EIO;return -1;}
	while(done<length){
		r=getrandom(at+done,length-done,0);
		if(r<0)return -1;
		if(r==0){errno=EIO;return -1;}
		done+=(size_t)r;
	}
	return 0;
}
