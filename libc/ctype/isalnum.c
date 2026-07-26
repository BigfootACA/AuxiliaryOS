#include<ctype.h>
#include<defines.h>

weak_func int isalnum(int c){
	return isalpha(c)||isdigit(c);
}