#include<defines.h>
#include<string.h>
#include<stddef.h>

char*__stpcpy_fallback(char*d,const char*s){
	if(unlikely(!d||!s))return NULL;
	for(;(*d=*s);s++,d++);
	*d=0;
	return d;
}
