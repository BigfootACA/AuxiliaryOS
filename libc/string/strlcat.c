#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strlcat_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return 0;
	size_t l=strnlen(d,n);
	if(l==n)return l+strlen(s);
	return l+strlcpy(d+l,s,n-l);
}
