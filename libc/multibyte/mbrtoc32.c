#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<uchar.h>

weak_func size_t mbrtoc32(char32_t*pc32,const char*s,size_t n,mbstate_t*ps){
	static mbstate_t internal_state;
	if(!ps)ps=(void*)&internal_state;
	if(!s)return mbrtoc32(0,"",1,ps);
	wchar_t wc;
	size_t ret=mbrtowc(&wc,s,n,ps);
	if(ret<=4&&pc32)*pc32=wc;
	return ret;
}
