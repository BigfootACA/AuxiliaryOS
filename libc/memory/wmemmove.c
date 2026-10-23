#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<string.h>
#include<wchar.h>

weak_func wchar_t *wmemmove(wchar_t*d,const wchar_t*s,size_t n){
	return memmove(d,s,n*sizeof(*d));
}
