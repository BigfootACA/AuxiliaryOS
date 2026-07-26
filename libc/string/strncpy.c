#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>

char*__strncpy_fallback(char*d,const char*s,size_t n){
	stpncpy(d,s,n);
	return d;
}
