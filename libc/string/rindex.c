#include<defines.h>
#include<string.h>

weak_func char*rindex(const char*s,int c){
	return strrchr(s,c);
}
