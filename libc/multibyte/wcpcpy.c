#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
weak_func wchar_t*wcpcpy(wchar_t*d,const wchar_t*s){return wcscpy(d,s)+wcslen(s);}
