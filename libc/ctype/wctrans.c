#include<defines.h>
#include<wchar.h>
#include<wctype.h>
#include<string.h>

weak_func wctrans_t wctrans(const char *class){
	if(strcmp(class,"toupper")==0)return (wctrans_t)1;
	if(strcmp(class,"tolower")==0)return (wctrans_t)2;
	return 0;
}
