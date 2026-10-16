#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

typedef unsigned long compare_word __attribute__((__may_alias__));

#if defined(__aarch64__)
__attribute__((target("general-regs-only")))
#endif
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
		const size_t block=8*width;
		while(n>=block){
			const compare_word*a=(const compare_word*)l,*b=(const compare_word*)r;
			compare_word difference=(a[0]^b[0])|(a[1]^b[1])|(a[2]^b[2])|(a[3]^b[3]);
			difference|=(a[4]^b[4])|(a[5]^b[5])|(a[6]^b[6])|(a[7]^b[7]);
			/* The reduction tests equality only. Keep l/r at this block's
			 * start so the word/byte tail finds the first unsigned difference. */
			if(difference)break;
			l+=block,r+=block,n-=block;
		}
		while(n>=width){
			if(*(const compare_word*)l!=*(const compare_word*)r)break;
			l+=width,r+=width,n-=width;
		}
	}
	for(;n&&*l==*r;n--,l++,r++);
	return n?*l-*r:0;
}
