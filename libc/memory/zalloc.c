#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

weak_func void*zalloc(size_t size){
	void*m=malloc(size);
	if(likely(m))memzero(m,size);
	return m;
}
