#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<errno.h>
#include<stdlib.h>
#include"internal.h"

weak_func int mbtowc(wchar_t*wc,const char*src,size_t n){
	unsigned c;
	const unsigned char*s=(const void*)src;
	wchar_t dummy;
	if(!s)return 0;
	if(!n)goto ilseq;
	if(!wc)wc=&dummy;
	if(*s<0x80)return(*wc=*s)!=0;
	if(MB_CUR_MAX==1)return (*wc=CODEUNIT(*s)),1;
	if(*s-SA>SB-SA)goto ilseq;
	c=bittab[*s++-SA];
	if(n<4&&((c<<(6*n-6))&(1U<<31)))goto ilseq;
	if(OOB(c,*s))goto ilseq;
	c=c<<6|(*s++-0x80);
	if(!(c&(1U<<31))){*wc=c;return 2;}
	if(*s-0x80u>=0x40)goto ilseq;
	c=c<<6|(*s++-0x80);
	if(!(c&(1U<<31))){*wc=c;return 3;}
	if(*s-0x80u>=0x40)goto ilseq;
	*wc=c<<6|(*s++-0x80);
	return 4;
ilseq:
	errno=EILSEQ;
	return -1;
}
