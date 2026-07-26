#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func wchar_t*wcsncat(wchar_t*d,const wchar_t*s,size_t n){
	wchar_t*a=d;
	d+=wcslen(d);
	while(n&&*s)n--,*d++=*s++;
	*d++=0;
	return a;
}
