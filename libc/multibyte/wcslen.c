#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func size_t wcslen(const wchar_t*s){
	const wchar_t*a;
	for(a=s;*s;s++);
	return s-a;
}
