#include<defines.h>
#include<wchar.h>
#include<wctype.h>
weak_func int iswalnum(wint_t wc){return iswdigit(wc)||iswalpha(wc);}
