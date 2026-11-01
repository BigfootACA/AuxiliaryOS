#include<signal.h>
#include<errno.h>
#include<syscall.h>

#if defined(__x86_64__)
#define SYS_sigaltstack 131
#else
#define SYS_sigaltstack 132
#endif

int sigaltstack(const stack_t*stack,stack_t*old){
	long r=syscall(SYS_sigaltstack,(uintptr_t)stack,(uintptr_t)old,0,0,0,0);
	if(r<0){errno=(int)-r;return -1;}
	return 0;
}

char*strsignal(int sig){
	static char*const descriptions[]={
		"Unknown signal","Hangup","Interrupt","Quit","Illegal instruction",
		"Trace/breakpoint trap","Aborted","Bus error","Floating point exception",
		"Killed","User defined signal 1","Segmentation fault",
		"User defined signal 2","Broken pipe","Alarm clock","Terminated",
		"Stack fault","Child exited","Continued","Stopped (signal)",
		"Stopped","Stopped (tty input)","Stopped (tty output)","Urgent I/O condition",
		"CPU time limit exceeded","File size limit exceeded","Virtual timer expired",
		"Profiling timer expired","Window changed","I/O possible","Power failure",
		"Bad system call"
	};
	if(sig<1||sig>31)return descriptions[0];
	return descriptions[sig];
}
