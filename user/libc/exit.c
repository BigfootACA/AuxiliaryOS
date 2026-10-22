#include<stdlib.h>
#include<stdint.h>
#include<syscall.h>

/*
 * exit_group(94) first so the whole process goes, then exit(93) as a
 * fallback. Neither returns; the loop is only there so this stays noreturn
 * if both somehow did. _exit ends the whole process too, as POSIX has it,
 * from whichever thread calls it, not that thread alone.
 */
noreturn void _exit(int status){
	syscall(94,(intn_t)status);
	syscall(93,(intn_t)status);
	while(1);
}

noreturn void exit(int status){
	_exit(status);
}
