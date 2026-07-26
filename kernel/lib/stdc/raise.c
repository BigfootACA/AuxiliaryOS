#include <defines.h>
#include <kernel/kernel.h>

weak_func noreturn void raise(int sig){
	panic("Kernel space signal raise: %d",sig);
}
