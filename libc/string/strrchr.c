#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

char*__strrchr_fallback(const char*s,int c){
	if(unlikely(!s))return NULL;
	return memrchr(s,c,strlen(s)+1);
}
