#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

int __strncmp_fallback(const char*_l,const char*_r,size_t n){
	const unsigned char*l=(void*)_l,*r=(void*)_r;
	if(unlikely(l==r))return 0;
	if(unlikely(!l||!r))return 1;
	if(!n--)return 0;
	for(;*l&&*r&&n&&*l==*r;l++,r++,n--);
	return*l -*r;
}
