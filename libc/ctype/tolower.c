#include<ctype.h>
#include<defines.h>

weak_func int tolower(int c){
	return (isupper(c))?(c|32):c;
}