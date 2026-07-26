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
#if defined(HAVE_ssize_t)
extern void swab(const void*,void*,ssize_t);
#endif
#ifdef __cplusplus
}
#endif
#endif