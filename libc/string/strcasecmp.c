#include<defines.h>
#include<string.h>
#include<ctype.h>

int __strcasecmp_fallback(const char*_l,const char*_r){
	const unsigned char*l=(void*)_l,*r=(void*)_r;
	if(unlikely(l==r))return 0;
	if(unlikely(!l||!r))return 1;
	for(;*l&&*r&&(*l==*r||tolower(*l)==tolower(*r));l++,r++);
	return tolower(*l)-tolower(*r);
}
