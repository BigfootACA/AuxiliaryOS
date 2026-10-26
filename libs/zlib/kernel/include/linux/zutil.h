/* SPDX-License-Identifier: Zlib */
#ifndef _LINUX_ZUTIL_H
#define _LINUX_ZUTIL_H
#include<linux/zlib.h>

typedef __SIZE_TYPE__ size_t;
extern void*memcpy(void*,const void*,size_t);
extern void*memset(void*,int,size_t);

#define fallthrough __attribute__((fallthrough))
#define CONFIG_HAVE_EFFICIENT_UNALIGNED_ACCESS 1
#define IS_ENABLED(x) (x)

static inline uLong zlib_adler32(uLong adler,const Byte*buf,uInt len){
	uLong s1=adler&0xffff,s2=(adler>>16)&0xffff;
	if(!buf)return 1;
	while(len--){
		s1+=*buf++;
		s2+=s1;
		if(!(len&0xfff)){
			s1%=65521;
			s2%=65521;
		}
	}
	return (s2%65521)<<16|(s1%65521);
}

#endif
