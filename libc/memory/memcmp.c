#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

typedef unsigned long compare_word __attribute__((__may_alias__));

int __memcmp_fallback(const void*vl,const void*vr,size_t n){
	const unsigned char*l=vl,*r=vr;
	if(unlikely(vl==vr))return 0;
	if(unlikely(!vl||!vr))return 1;
	const size_t width=sizeof(compare_word),mask=width-1;
	/* Matching alignments can advance together without unaligned loads.
	 * A whole word is read only when all of its bytes belong to the range.
	 * Word ordering is never used: the byte tail finds the first unsigned
	 * difference, independently of host endianness. */
	if(!(((uintptr_t)l^(uintptr_t)r)&mask)){
		while(n&&((uintptr_t)l&mask)){
			if(*l!=*r)return *l-*r;
			n--,l++,r++;
		}
		while(n>=width){
			if(*(const compare_word*)l!=*(const compare_word*)r)break;
			l+=width,r+=width,n-=width;
		}
	}
	for(;n&&*l==*r;n--,l++,r++);
	return n?*l-*r:0;
}
