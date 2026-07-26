#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strlncat_fallback(char*d,const char*s,size_t n,size_t c){
	if(unlikely(!d||!s))return 0;
	size_t l=strnlen(d,n);
	size_t x=strnlen(s,c);
	if(l==n)return l+x;
	return l+strlcpy(d+l,s,MIN(n-l,x+1));
}
