#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

weak_func char*strtok_r(char*s,const char*sep,char**p){
	if(!s&&!(s=*p))return NULL;
	s+=strspn(s,sep);
	if(!*s)return *p=0;
	*p=s+strcspn(s,sep);
	if(**p)*(*p)++=0;
	else *p=0;
	return s;
}
