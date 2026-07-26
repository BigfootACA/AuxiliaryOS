#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func wchar_t*wmemcpy(wchar_t*d,const wchar_t*s,size_t n){
	wchar_t*a=d;
	while(n--)*d++=*s++;
	return a;
}
