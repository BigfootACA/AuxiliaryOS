#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

size_t __strlcpy_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return 0;
	size_t len=strlen(s);
	if(n){
		// whatever fits, and always the terminator
		size_t copy=len<n?len:n-1;
		memcpy(d,s,copy);
		d[copy]=0;
	}
	return len;
}
