#include<defines.h>
#include<string.h>

int __strcoll_fallback(const char*l,const char*r){
	return strcmp(l,r);
}
