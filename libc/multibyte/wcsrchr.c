#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<wchar.h>

weak_func wchar_t*wcsrchr(const wchar_t*s,wchar_t c){
	const wchar_t*p;
	for(p=s+wcslen(s);p>=s&&*p!=c;p--);
	return p>=s?(wchar_t*)p:0;
}
