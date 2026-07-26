#include<ctype.h>
#include<defines.h>

weak_func int isalpha(int c){
	return ((unsigned)c|32)-'a'<26;
}
