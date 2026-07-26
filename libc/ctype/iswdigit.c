#include<defines.h>
#include<wchar.h>
#include<wctype.h>
weak_func int iswdigit(wint_t wc){return (unsigned)wc-'0'<10;}
