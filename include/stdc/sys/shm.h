#ifndef _SYS_SHM_H
#define _SYS_SHM_H

#include<stddef.h>
#include<stdint.h>
#include<sys/ipc.h>
#include<sys/types.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef unsigned long shmatt_t;

/* Linux asm-generic struct shmid64_ds. */
struct shmid_ds{
	struct ipc_perm shm_perm;
	size_t shm_segsz;
	time_t shm_atime;
	time_t shm_dtime;
	time_t shm_ctime;
	pid_t shm_cpid;
	pid_t shm_lpid;
	shmatt_t shm_nattch;
	unsigned long __unused[2];
}
#if defined(__arm__)
__attribute__((packed,aligned(4)))
#endif
;
#if defined(__arm__)
static_assert(sizeof(struct shmid_ds)==84,"ARM shmid64_ds ABI size mismatch");
#endif

#define SHM_RDONLY 010000
#define SHM_RND    020000
#define SHM_REMAP  040000
#define SHM_EXEC   0100000
#define SHM_LOCK     11
#define SHM_UNLOCK   12
#define SHM_STAT     13
#define SHM_STAT_ANY 15
#define SHMLBA 4096

#ifdef USER
extern int shmget(key_t key,size_t size,int flags);
extern void*shmat(int id,const void*address,int flags);
extern int shmdt(const void*address);
extern int shmctl(int id,int command,struct shmid_ds*buffer);
#endif

#ifdef __cplusplus
}
#endif

#endif
