#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<uchar.h>

weak_func size_t mbrtoc16(char16_t*pc16,const char*s,size_t n,mbstate_t*ps){
	static mbstate_t internal_state;
	if(!ps)ps=&internal_state;
	unsigned*pending=(unsigned*)ps;
	if(!s)return mbrtoc16(0,"",1,ps);
	if((int)*pending>0){
 		if(pc16)*pc16=*pending;
		*pending=0;
		return -3;
	}
	wchar_t wc;
	size_t ret=mbrtowc(&wc,s,n,ps);
	if(ret<=4){
		if((uint32_t)wc>=0x10000){
			*pending=(wc&0x3ff)+0xdc00;
			wc=0xd7c0+(wc>>10);
		}
		if(pc16)*pc16=wc;
	}
	return ret;
}
