#include<defines.h>
#include<string.h>

char*__strcpy_fallback(char*d,const char*s){
	stpcpy(d,s);
	return d;
}
