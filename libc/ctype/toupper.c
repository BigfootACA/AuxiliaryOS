#include<ctype.h>
#include<defines.h>

weak_func int toupper(int c){
	return (islower(c))?(c&0x5f):c;
}