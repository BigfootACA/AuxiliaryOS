#include<defines.h>
#include<wchar.h>
#include<wctype.h>
weak_func int iswlower(wint_t wc){return towupper(wc)!=wc;}
