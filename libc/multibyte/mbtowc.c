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
	if(!n)ERET(EILSEQ);
	if(!wc)wc=&dummy;
	if(*s<0x80)return(*wc=*s)!=0;
	if(MB_CUR_MAX==1)return (*wc=CODEUNIT(*s)),1;
	if(*s-SA>SB-SA)ERET(EILSEQ);
	c=bittab[*s++-SA];
	if(n<4&&((c<<(6*n-6))&(1U<<31)))ERET(EILSEQ);
	if(OOB(c,*s))ERET(EILSEQ);
	c=c<<6|(*s++-0x80);
	if(!(c&(1U<<31))){*wc=c;return 2;}
	if(*s-0x80u>=0x40)ERET(EILSEQ);
	c=c<<6|(*s++-0x80);
	if(!(c&(1U<<31))){*wc=c;return 3;}
	if(*s-0x80u>=0x40)ERET(EILSEQ);
	*wc=c<<6|(*s++-0x80);
	return 4;
}
