#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
weak_func wchar_t*wcscat(wchar_t*dest,const wchar_t*src){wcscpy(dest+wcslen(dest),src);return dest;}
