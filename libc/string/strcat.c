#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>

char*__strcat_fallback(char*dest,const char*src){
	if(unlikely(!dest||!src))return NULL;
	strcpy(dest+strlen(dest),src);
	return dest;
}
