#ifndef _SYS_IPC_H
#define _SYS_IPC_H

#include<stdint.h>
#include<sys/types.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef int key_t;

/* Linux asm-generic struct ipc64_perm, which arm64 uses unchanged. */
struct ipc_perm{
	key_t __key;
	uid_t uid;
	gid_t gid;
	uid_t cuid;
	gid_t cgid;
	unsigned int mode;
	unsigned short __seq;
	unsigned short __pad;
	unsigned long __unused[2];
};

#define IPC_PRIVATE ((key_t)0)
#define IPC_CREAT  01000
#define IPC_EXCL   02000
#define IPC_NOWAIT 04000
#define IPC_RMID 0
#define IPC_SET  1
#define IPC_STAT 2
#define IPC_INFO 3

#ifdef USER
extern key_t ftok(const char*path,int project);
#endif

#ifdef __cplusplus
}
#endif

#endif
