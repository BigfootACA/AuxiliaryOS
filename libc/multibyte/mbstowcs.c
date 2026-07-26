#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<stdlib.h>
weak_func size_t mbstowcs(wchar_t*ws,const char*s,size_t wn){return mbsrtowcs(ws,(void*)&s,wn,0);}
