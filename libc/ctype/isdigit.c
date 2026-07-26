#include<ctype.h>
#include<defines.h>

weak_func int isdigit(int c){
	return (unsigned)c-'0'<10;
}
