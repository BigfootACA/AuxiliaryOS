#include<defines.h>
#include<ctype.h>
weak_func int isascii(int c){return !(c&~0x7f);}
