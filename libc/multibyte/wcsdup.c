#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<wchar.h>
#include<stdlib.h>

weak_func wchar_t*wcsdup(const wchar_t*s){
	size_t l=wcslen(s);
	wchar_t*d=malloc((l+1)*sizeof(wchar_t));
	if(!d)EPRET(ENOMEM);
	return wmemcpy(d,s,l+1);
}
