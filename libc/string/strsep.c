#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

char*__strsep_fallback(char**str,const char*sep){
	char *s=*str,*end;
	if(!s)return NULL;
	end=s+strcspn(s,sep);
	if(*end)*end++=0;
	else end=0;
	*str=end;
	return s;
}
