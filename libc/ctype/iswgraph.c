#include<defines.h>
#include<wchar.h>
#include<wctype.h>
weak_func int iswgraph(wint_t wc){return !iswspace(wc)&&iswprint(wc);}
