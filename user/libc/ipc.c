/* Linux-compatible System V shared memory wrappers. */
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<syscall.h>
#include<sys/ipc.h>
#include<sys/shm.h>
#include<sys/stat.h>

#if defined(__x86_64__)
#define SYS_shmget 29
#define SYS_shmat 30
#define SYS_shmctl 31
#define SYS_shmdt 67
#else
#define SYS_shmget 194
#define SYS_shmctl 195
#define SYS_shmat 196
#define SYS_shmdt 197
#endif

/* The same folding glibc and musl use, so keys agree with Linux programs. */
key_t ftok(const char*path,int project){
	struct stat info;
	if(stat(path,&info)<0)return -1;
	return (key_t)((info.st_ino&0xffffU)|((info.st_dev&0xffU)<<16)|(((unsigned)project&0xffU)<<24));
}

int shmget(key_t key,size_t size,int flags){
	intn_t result=syscall(SYS_shmget,(uintn_t)(intn_t)key,(uintn_t)size,(uintn_t)(intn_t)flags);
	if(result<0){errno=(int)-result;return -1;}
	return (int)result;
}

void*shmat(int id,const void*address,int flags){
	intn_t result=syscall(SYS_shmat,(uintn_t)(intn_t)id,(uintn_t)address,(uintn_t)(intn_t)flags);
	if(result<0&&result>-4096){errno=(int)-result;return (void*)-1;}
	return (void*)(uintptr_t)result;
}

int shmdt(const void*address){
	intn_t result=syscall(SYS_shmdt,(uintn_t)address);
	if(result<0){errno=(int)-result;return -1;}
	return 0;
}

int shmctl(int id,int command,struct shmid_ds*buffer){
	intn_t result=syscall(SYS_shmctl,(uintn_t)(intn_t)id,(uintn_t)(intn_t)command,(uintn_t)buffer);
	if(result<0){errno=(int)-result;return -1;}
	return (int)result;
}
