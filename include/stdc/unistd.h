#ifndef _UNISTD_H
#define _UNISTD_H
#ifdef __cplusplus
extern "C"{
#endif
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
extern int usleep(unsigned);
extern unsigned sleep(unsigned);
extern int pause(void);
#ifdef USER
/*
 * The descriptor calls, for user programs only. They are thin wrappers over
 * the syscall trampoline that turn the kernel's negative errno into the
 * errno variable and a -1 return, which is what a caller written against
 * POSIX expects.
 */
#if defined(HAVE_ssize_t)&&defined(HAVE_size_t)&&defined(HAVE_off_t)
extern int open(const char*path,int flags,...);
extern int openat(int dirfd,const char*path,int flags,...);
extern int close(int fd);
extern ssize_t read(int fd,void*buf,size_t len);
extern ssize_t write(int fd,const void*buf,size_t len);
extern off_t lseek(int fd,off_t off,int whence);
extern int ftruncate(int fd,off_t len);
extern int dup(int fd);
extern int dup2(int old,int new);
extern int dup3(int old,int new,int flags);
extern int fcntl(int fd,int cmd,...);
extern int pipe(int fds[2]);
extern int pipe2(int fds[2],int flags);
extern ssize_t getdents64(int fd,void*buf,size_t len);
#endif
#endif
#if defined(HAVE_ssize_t)
extern void swab(const void*,void*,ssize_t);
#endif
#ifdef __cplusplus
}
#endif
#endif