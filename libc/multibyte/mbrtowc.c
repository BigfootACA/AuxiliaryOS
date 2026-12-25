#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<wchar.h>
#include<stdlib.h>
#include"internal.h"

weak_func size_t mbrtowc(wchar_t*wc,const char*src,size_t n,mbstate_t*st){
	unsigned c;
	wchar_t dummy;
	static mbstate_t internal_state;
	const unsigned char*s=(const void*)src;
	const unsigned N=n;
	if(!st)st=(void*)&internal_state;
	c=*(unsigned*)st;
	if(!s){
		if(c)goto ilseq;
		return 0;
	}else if(!wc)wc=&dummy;
	if(!n)return -2;
	if(!c){
		if(*s<0x80)return (*wc=*s)!=0;
		if(MB_CUR_MAX==1)return (*wc=CODEUNIT(*s)),1;
		if(*s-SA>SB-SA)goto ilseq;
		c=bittab[*s++-SA],n--;
	}
	if(n){
		if(OOB(c,*s))goto ilseq;
		while(1){
			c=c<<6|(*s++-0x80),n--;
			if(!(c&(1U<<31))){
				*(unsigned*)st=0,*wc=c;
				return N-n;
			}
			if(!n)break;
			if(*s-0x80u>=0x40)goto ilseq;
		}
	}
	*(unsigned*)st=c;
	return -2;
ilseq:
	*(unsigned*)st=0;
	errno=EILSEQ;
	return -1;
}
