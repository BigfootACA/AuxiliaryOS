#include<defines.h>
#include<defines.h>
#include<stdlib.h>

weak_func unsigned long strtoul(const char*str,char**end,int base){
	return strtoull(str,end,base);
}
