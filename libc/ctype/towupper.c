#include<defines.h>
#include<wchar.h>
#include<wctype.h>
wint_t towupper(wint_t wc){return wcasemap(wc,1);}
