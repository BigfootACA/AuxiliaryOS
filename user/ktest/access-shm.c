/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<string.h>
#include<unistd.h>
#include<sys/shm.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include"access.h"

extern void ktest_check(bool ok,const char*what);

static bool shm_other(int id,key_t key){
	int status;
	pid_t child=fork();
	if(!child){
		struct shmid_ds ds={0};
		if(setgroups(0,NULL)||setresgid(2000,2000,2000)||
			setresuid(2000,2000,2000))_exit(120);
		if(shmget(key,0,0400)!=-1||errno!=EACCES)_exit(121);
		if(shmat(id,NULL,SHM_RDONLY)!=(void*)-1||errno!=EACCES)_exit(122);
		if(shmctl(id,IPC_STAT,&ds)!=-1||errno!=EACCES)_exit(123);
		if(shmctl(id,IPC_SET,&ds)!=-1||errno!=EPERM)_exit(124);
		if(shmctl(id,IPC_RMID,NULL)!=-1||errno!=EPERM)_exit(125);
		if(shmctl(id,SHM_LOCK,NULL)!=-1||errno!=EPERM)_exit(126);
		_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool shm_owner(int id){
	int status;
	pid_t child=fork();
	if(!child){
		struct shmid_ds ds;
		if(setresuid(1000,1000,1000))_exit(120);
		void*address=shmat(id,NULL,SHM_RDONLY);
		if(address==(void*)-1||shmdt(address))_exit(121);
		if(shmat(id,NULL,0)!=(void*)-1||errno!=EACCES)_exit(122);
		if(shmat(id,NULL,SHM_RDONLY|SHM_EXEC)!=(void*)-1||errno!=EACCES)_exit(123);
		if(shmctl(id,IPC_STAT,&ds)||ds.shm_perm.uid!=1000)_exit(124);
		ds.shm_perm.mode=0600;
		if(shmctl(id,IPC_SET,&ds))_exit(125);
		address=shmat(id,NULL,0);
		if(address==(void*)-1||shmdt(address))_exit(126);
		_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool shm_readonly(int id){
	int status;
	pid_t child=fork();
	if(!child){
		if(setresuid(1000,1000,1000))_exit(120);
		void*address=shmat(id,NULL,SHM_RDONLY);
		if(address==(void*)-1)_exit(121);
		bool good=mprotect(address,4096,PROT_READ|PROT_WRITE)<0&&errno==EACCES;
		if(shmdt(address))_exit(122);
		_exit(good?0:123);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static void test_access_shm(void){
	key_t key=0x42530000+(getpid()&0xffff);
	int id=shmget(key,4096,IPC_CREAT|IPC_EXCL|0400);
	struct shmid_ds ds;
	ktest_check(id>=0,"create a shared-memory access fixture");
	if(id<0)return;
	ktest_check(!shmctl(id,IPC_STAT,&ds)&&ds.shm_perm.cuid==getuid()&&
		ds.shm_perm.cgid==getgid(),"shared memory records its creator credentials");
	ds.shm_perm.uid=1000;
	ds.shm_perm.gid=1000;
	ktest_check(!shmctl(id,IPC_SET,&ds),"the segment owner can transfer ownership");
	ktest_check(shm_readonly(id),"a read-only shared-memory attachment cannot gain write permission");
	ktest_check(shm_other(id,key),
		"unrelated users cannot read or administer a private shared-memory segment");
	ktest_check(shm_owner(id),
		"shared-memory read, write and execute permissions follow the owner mode");
	ktest_check(!shmctl(id,IPC_RMID,NULL),
		"the original creator can remove a transferred shared-memory segment");
}
KTEST_ACCESS(shm_access,"access-shm",test_access_shm);
