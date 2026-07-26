#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<stdlib.h>

weak_func void*memdup(const void*mem,size_t len){
	if(unlikely(!mem||len<=0))EPRET(EINVAL);
	void*dup=malloc(len);
	if(unlikely(!dup))EPRET(ENOMEM);
	memcpy(dup,mem,len);
	return dup;
}
