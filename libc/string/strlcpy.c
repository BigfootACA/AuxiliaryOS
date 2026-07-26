#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strlcpy_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return 0;
	char*d0=d;
	if(n--)strncpy(d,s,n);
	return d-d0+strlen(s);
}
