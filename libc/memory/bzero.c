#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

weak_func void bzero(void*s,size_t n){
	memzero(s,n);
}
