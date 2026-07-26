#include<defines.h>
#include<string.h>
#include<stddef.h>

char*__strchr_fallback(const char*s,int c){
	if(unlikely(!s))return NULL;
	char*r=strchrnul(s,c);
	return*(unsigned char*)r==(unsigned char)c?r:0;
}
