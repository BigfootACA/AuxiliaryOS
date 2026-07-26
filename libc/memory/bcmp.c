#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

weak_func int bcmp(const void*s1,const void*s2,size_t n){
	return memcmp(s1,s2,n);
}
