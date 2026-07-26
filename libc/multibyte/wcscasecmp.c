#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
weak_func int wcscasecmp(const wchar_t *l,const wchar_t*r){return wcsncasecmp(l,r,-1);}
