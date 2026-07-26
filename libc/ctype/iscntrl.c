#include<ctype.h>
#include<defines.h>

weak_func int iscntrl(int c){
	return (unsigned)c<' '||c==0x7f;
}
