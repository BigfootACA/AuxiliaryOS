#include<defines.h>
#include<wchar.h>
weak_func int mbsinit(const mbstate_t*st){return !st||!*(unsigned*)st;}
