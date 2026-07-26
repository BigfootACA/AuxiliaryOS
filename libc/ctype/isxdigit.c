#include<ctype.h>
#include<defines.h>

weak_func int isxdigit(int c){
	return isdigit(c)||((unsigned)c|32)-'a'< 6;
}
