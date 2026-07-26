#include<defines.h>
#include<defines.h>
#include<stdlib.h>

weak_func long strtol(const char*str,char**end,int base){
	return strtoll(str,end,base);
}
