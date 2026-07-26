#include<ctype.h>
#include<defines.h>

weak_func int isgraph(int c){
	return (unsigned)c-0x21<0x5e;
}
