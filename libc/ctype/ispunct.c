#include<ctype.h>
#include<defines.h>

weak_func int ispunct(int c){
	return isgraph(c)&&!isalnum(c);
}
