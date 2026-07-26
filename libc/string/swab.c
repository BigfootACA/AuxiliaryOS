#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<unistd.h>

weak_func void swab(const void*s,void*d,ssize_t n){
	const char*src=s;
	char*dest=d;
	for(;n>1;n-=2){
		dest[0]=src[1];
		dest[1]=src[0];
		dest+=2;
		src+=2;
	}
}
