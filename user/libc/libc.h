
extern void check_linux(void);
extern int main(int argc,char**argv);
extern int user_libc_start_initialize(void*arg);
extern int user_libc_start_finialize(void*arg);
extern void __libc_stack_guard_init(const void*random);
// the thread's own record of having entered abort(); NULL before threads are set up
extern int*__pthread_abort_flag(void);
extern char**environ;
