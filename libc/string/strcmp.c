#include<defines.h>
#include<string.h>

int __strcmp_fallback(const char*l,const char*r){
	if(unlikely(l==r))return 0;
	if(unlikely(!l||!r))return 1;
	for(;*l==*r&&*l;l++,r++);
	return *(unsigned char*)l-*(unsigned char*)r;
}
