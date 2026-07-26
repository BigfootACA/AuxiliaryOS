#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

char*__stpncpy_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return NULL;
	for(;n&&(*d=*s);n--,s++,d++);
	memzero(d,n);
	return d;
}
