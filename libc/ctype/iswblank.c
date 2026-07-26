#include<defines.h>
#include<wchar.h>
#include<wctype.h>
#include<ctype.h>
weak_func int iswblank(wint_t wc){return isblank(wc);}
