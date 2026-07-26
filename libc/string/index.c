#include<defines.h>
#include<string.h>

weak_func char*index(const char*s,int c){
	return strchr(s,c);
}
