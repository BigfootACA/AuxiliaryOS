#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

char*__strncat_fallback(char*d,const char*s,size_t n){
	if(unlikely(!d||!s))return NULL;
	char*a=d;
	d+=strlen(d);
	while(n&&*s)n--,*d++=*s++;
	*d++=0;
	return a;
}
