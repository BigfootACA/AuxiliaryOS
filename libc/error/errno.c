#include<defines.h>

/* Keep the symbol for objects built against the older errno declaration. */
int errno;

weak_func int*__errno_location(void){
	return &errno;
}
