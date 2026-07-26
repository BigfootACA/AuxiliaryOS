#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

#define BITOP(a,b,op)((a)[(size_t)(b)/(8*sizeof*(a))] op(size_t)1<<((size_t)(b)%(8*sizeof*(a))))
size_t __strcspn_fallback(const char*s,const char*c){
	if(unlikely(!s||!c))return 0;
	const char*a=s;
	size_t byteset[32/sizeof(size_t)];
	if(!c[0]||!c[1])return strchrnul(s,*c)-a;
	memzero(byteset,sizeof(byteset));
	for(;*c&&BITOP(byteset,*(unsigned char*)c,|=);c++);
	for(;*s&&!BITOP(byteset,*(unsigned char*)s,&);s++);
	return s-a;
}
