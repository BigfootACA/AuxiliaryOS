#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>

weak_func int wctomb(char*s,wchar_t wc){
	if(!s)return 0;
	return wcrtomb(s,wc,0);
}
