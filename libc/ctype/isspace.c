#include<ctype.h>
#include<defines.h>

weak_func int isspace(int c){
	return c==' '||(unsigned)c-'\t'<5;
}
