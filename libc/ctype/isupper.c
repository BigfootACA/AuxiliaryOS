#include<ctype.h>
#include<defines.h>

weak_func int isupper(int c){
	return (unsigned)c-'A'<26;
}
