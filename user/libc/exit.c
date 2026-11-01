#include<stdlib.h>
#include<stdint.h>
#include<syscall.h>

#if defined(__x86_64__)
#define SYS_EXIT_GROUP 231
#define SYS_EXIT 60
#else
#define SYS_EXIT_GROUP 94
#define SYS_EXIT 93
#endif

/*
 * exit_group first so the whole process goes, then exit as a fallback.
 * Neither returns; if both somehow did, trapping says so at once instead
 * of spinning where nothing can see it. _exit ends the whole process too,
 * as POSIX has it, from whichever thread calls it, not that thread alone.
 */
noreturn void _exit(int status){
	syscall(SYS_EXIT_GROUP,(intn_t)status);
	syscall(SYS_EXIT,(intn_t)status);
	__builtin_trap();
}

noreturn void exit(int status){
	_exit(status);
}
