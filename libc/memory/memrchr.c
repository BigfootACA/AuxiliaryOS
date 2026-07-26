#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<stddef.h>
#include<implement.h>

void*__memrchr_fallback(const void*m,int c,size_t n){
	const unsigned char*s=m;
	if(unlikely(!m))return NULL;
	c=(unsigned char)c;
	while(n--)if(s[n]==c)return(void*)(s+n);
	return 0;
}
