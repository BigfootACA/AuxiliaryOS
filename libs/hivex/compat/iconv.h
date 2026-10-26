#ifndef _ICONV_H
#define _ICONV_H
#include<stddef.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct hivex_iconv*hivex_iconv_t;
typedef hivex_iconv_t iconv_t;

extern iconv_t iconv_open(const char*to,const char*from);
extern size_t iconv(
	iconv_t conversion,char**in,size_t*in_left,char**out,size_t*out_left
);
extern int iconv_close(iconv_t conversion);

#ifdef __cplusplus
}
#endif

#endif
