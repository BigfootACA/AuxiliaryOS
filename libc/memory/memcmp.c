#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

int __memcmp_fallback(const void*vl,const void*vr,size_t n){
	const unsigned char*l=vl,*r=vr;
	if(unlikely(vl==vr))return 0;
	if(unlikely(!vl||!vr))return 1;
	for(;n&&*l==*r;n--,l++,r++);
	return n?*l-*r:0;
}
