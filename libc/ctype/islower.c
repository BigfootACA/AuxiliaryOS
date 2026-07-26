#include<ctype.h>
#include<defines.h>

weak_func int islower(int c){
	return (unsigned)c-'a'<26;
}
