#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

char*__strchrnul_fallback(const char*s,int c){
	if(unlikely(!s))return NULL;
	c=(unsigned char)c;
	if(!c)return (char*)s+strlen(s);
	for(;*s&&*(unsigned char*)s!=c;s++);
	return (char*)s;
}
