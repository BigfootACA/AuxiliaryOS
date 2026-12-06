#ifndef _UNISTD_H
#define _UNISTD_H
#include<stdint.h>
#ifdef __cplusplus
extern "C"{
#endif
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#ifdef USER
extern int usleep(unsigned);
extern unsigned sleep(unsigned);
#else
extern void usleep(uint64_t microseconds);
extern void sleep(uint64_t seconds);
#endif
extern void _exit(int status) __attribute__((__noreturn__));
extern int pause(void);
extern char*optarg;
extern int optind;
extern int opterr;
extern int optopt;
extern int optreset;
extern int getopt(int argc,char*const argv[],const char*optstring);
#ifdef USER
// uid_t and gid_t, which POSIX has this header give
#include<sys/types.h>
/*
 * The descriptor calls, for user programs only. They are thin wrappers over
 * the syscall trampoline that turn the kernel's negative errno into the
 * errno variable and a -1 return, which is what a caller written against
 * POSIX expects.
 */
#if defined(HAVE_ssize_t)&&defined(HAVE_size_t)&&defined(HAVE_off_t)
extern int open(const char*path,int flags,...);
extern int openat(int dirfd,const char*path,int flags,...);
extern int mkdirat(int dirfd,const char*path,mode_t mode);
extern int renameat2(int olddir,const char*old,int newdir,const char*new,
	unsigned flags);
extern int symlinkat(const char*target,int dirfd,const char*path);
extern ssize_t readlinkat(int dirfd,const char*path,char*buf,size_t len);
extern int close(int fd);
extern int close_range(unsigned first,unsigned last,int flags);
extern ssize_t read(int fd,void*buf,size_t len);
extern ssize_t write(int fd,const void*buf,size_t len);
extern ssize_t pread(int fd,void*buf,size_t len,off_t off);
extern ssize_t pwrite(int fd,const void*buf,size_t len,off_t off);
extern off_t lseek(int fd,off_t off,int whence);
extern int ftruncate(int fd,off_t len);
extern int fsync(int fd);
extern int fdatasync(int fd);
extern int truncate(const char*path,off_t len);
extern int dup(int fd);
extern int dup2(int old,int new);
extern int dup3(int old,int new,int flags);
extern int fcntl(int fd,int cmd,...);
extern int pipe(int fds[2]);
extern int pipe2(int fds[2],int flags);
extern ssize_t getdents64(int fd,void*buf,size_t len);
extern pid_t fork(void);
extern int execve(const char*path,char*const argv[],char*const envp[]);
extern int execv(const char*path,char*const argv[]);
extern int execvp(const char*file,char*const argv[]);
extern pid_t getpid(void);
extern pid_t getppid(void);
extern pid_t getpgrp(void);
extern pid_t getpgid(pid_t pid);
extern int setpgid(pid_t pid,pid_t pgid);
extern pid_t getsid(pid_t pid);
extern pid_t setsid(void);
extern int unshare(int flags);
extern int setns(int fd,int nstype);
extern int gethostname(char*name,size_t len);
extern int sethostname(const char*name,size_t len);
extern int getdomainname(char*name,size_t len);
extern int setdomainname(const char*name,size_t len);
extern uid_t getuid(void);
extern uid_t geteuid(void);
extern gid_t getgid(void);
extern gid_t getegid(void);
extern int setuid(uid_t uid);
extern int setgid(gid_t gid);
extern int setreuid(uid_t r,uid_t e);
extern int setregid(gid_t r,gid_t e);
extern int seteuid(uid_t e);
extern int setegid(gid_t e);
extern int setresuid(uid_t r,uid_t e,uid_t s);
extern int setresgid(gid_t r,gid_t e,gid_t s);
extern int getresuid(uid_t*r,uid_t*e,uid_t*s);
extern int getresgid(gid_t*r,gid_t*e,gid_t*s);
extern int getgroups(int size,gid_t list[]);
extern int setgroups(size_t size,const gid_t*list);
extern int chown(const char*path,uid_t uid,gid_t gid);
extern int lchown(const char*path,uid_t uid,gid_t gid);
extern int fchown(int fd,uid_t uid,gid_t gid);
extern int fchownat(int dirfd,const char*path,uid_t uid,gid_t gid,int flags);
extern int access(const char*path,int mode);
extern int faccessat(int dirfd,const char*path,int mode,int flags);
extern int chdir(const char*path);
extern int fchdir(int fd);
extern int chroot(const char*path);
extern char*getcwd(char*buf,size_t len);
extern int rmdir(const char*path);
extern int unlink(const char*path);
extern int unlinkat(int dir,const char*path,int flags);
extern int link(const char*oldpath,const char*newpath);
extern int linkat(int olddir,const char*oldpath,int newdir,const char*newpath,int flags);
extern int symlink(const char*target,const char*path);
extern ssize_t readlink(const char*path,char*buf,size_t len);
extern int isatty(int fd);
extern void sync(void);
extern unsigned sleep(unsigned seconds);
extern int usleep(unsigned usec);
struct perf_event_attr;
extern int perf_event_open(
	const struct perf_event_attr*attr,pid_t pid,int cpu,
	int group_fd,unsigned long flags
);
#endif
#endif
#if defined(HAVE_ssize_t)
extern void swab(const void*,void*,ssize_t);
#endif
#ifdef __cplusplus
}
#endif
#endif
