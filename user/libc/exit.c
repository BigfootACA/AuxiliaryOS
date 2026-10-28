#include<stdlib.h>
#include<stdint.h>
#include<syscall.h>

/*
 * exit_group(94) first so the whole process goes, then exit(93) as a
 * fallback. Neither returns; if both somehow did, trapping says so at once
 * instead of spinning where nothing can see it. _exit ends the whole process
 * too, as POSIX has it, from whichever thread calls it, not that thread alone.
 */
noreturn void _exit(int status){
	syscall(94,(intn_t)status);
	syscall(93,(intn_t)status);
	__builtin_trap();
}

noreturn void exit(int status){
	_exit(status);
}
