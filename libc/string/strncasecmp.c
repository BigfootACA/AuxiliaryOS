#include<defines.h>
#include<string.h>
#include<assert.h>
#include<stdint.h>
#include<ctype.h>

int __strncasecmp_fallback(const char*_l,const char*_r,size_t n){
	const unsigned char*l=(void*)_l,*r=(void*)_r;
	if(unlikely(l==r))return 0;
	if(unlikely(!l||!r))return 1;
	if(!n--)return 0;
	for(;*l&&*r&&n&&(*l==*r||tolower(*l)==tolower(*r));l++,r++,n--);
	return tolower(*l)-tolower(*r);
}
