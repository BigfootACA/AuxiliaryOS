#include<errno.h>
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdlib.h>

weak_func void*calloc(size_t nmemb,size_t size){
	return zalloc(size*nmemb);
}
