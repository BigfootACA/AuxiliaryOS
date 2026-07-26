#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

weak_func void bcopy(const void*s1,void*s2,size_t n){
	memmove(s2,s1,n);
}
