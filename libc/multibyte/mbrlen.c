#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<stdlib.h>

weak_func size_t mbrlen(const char*s,size_t n,mbstate_t*st){
	static mbstate_t internal;
	return mbrtowc(0,s,n,st?st:&internal);
}
