#include<defines.h>
#include<wchar.h>
#include<wctype.h>
weak_func wint_t towlower(wint_t wc){return wcasemap(wc,0);}
