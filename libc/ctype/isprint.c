#include<ctype.h>
#include<defines.h>

weak_func int isprint(int c){
	return (unsigned)c-' '<0x5f;
}
