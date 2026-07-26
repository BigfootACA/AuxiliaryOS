#include<stdlib.h>

weak_func noreturn void exit(int status){
	(void)status;
	while(1);
}
