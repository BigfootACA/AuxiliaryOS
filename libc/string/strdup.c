#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<stdlib.h>

weak_func char*strdup(const char*str){
	if(unlikely(!str))EPRET(EINVAL);
	size_t len=strlen(str);
	void*dup=malloc(len+1);
	if(unlikely(!dup))EPRET(ENOMEM);
	memcpy(dup,str,len+1);
	return dup;
}
