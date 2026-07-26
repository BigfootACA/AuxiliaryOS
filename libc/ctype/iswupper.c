#include<defines.h>
#include<wchar.h>
#include<wctype.h>
weak_func int iswupper(wint_t wc){return towlower(wc)!=wc;}
