#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<stdlib.h>
weak_func int mblen(const char*s,size_t n){return mbtowc(0,s,n);}
