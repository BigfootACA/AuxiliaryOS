#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<wchar.h>

weak_func wchar_t*wcspbrk(const wchar_t*s,const wchar_t*b){
	s+=wcscspn(s,b);
	return *s?(wchar_t*)s:NULL;
}
