/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System V shared memory: shmget, shmat, shmdt and shmctl with the Linux
 * arm64 ABI. Each segment owns one shmem file; an attachment is a shared
 * mapping of that file, so it holds a file reference of its own and keeps the
 * memory after IPC_RMID until it is detached, exactly as Linux does. The
 * attach count is the file's reference count minus the segment's own.
 *
 * Segment ids carry a sequence number above the slot index so that an id
 * from a removed segment never names the segment that reuses its slot.
 */

#include<errno.h>
#include<defines.h>
#include<string.h>
#include"../../task/task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/syscall.h>
#include<kernel/time/timer.h>
#include<kernel/ns/ipc.h>
#include<kernel/ns/capable.h>

#define IPC_PRIVATE 0
#define IPC_CREAT 01000U
#define IPC_EXCL 02000U
#define IPC_RMID 0
#define IPC_SET 1
#define IPC_STAT 2
#define IPC_INFO 3
#define IPC_64 0x100
#define SHM_LOCK 11
#define SHM_UNLOCK 12
#define SHM_STAT 13
#define SHM_INFO 14
#define SHM_STAT_ANY 15
#define SHM_RDONLY 010000U
#define SHM_RND 020000U
#define SHM_REMAP 040000U
#define SHM_EXEC 0100000U

#define SHM_NAME_PREFIX "SYSV"

/* struct ipc64_perm and struct shmid64_ds from the asm-generic Linux ABI. */
typedef struct shm_ipc_perm{
	int32_t key;
	uint32_t uid;
	uint32_t gid;
	uint32_t cuid;
	uint32_t cgid;
	uint32_t mode;
	uint16_t seq;
	uint16_t pad;
	uintn_t unused[2];
}shm_ipc_perm;

typedef struct shm_ds{
	shm_ipc_perm perm;
	uintn_t segsz;
	int64_t atime;
	int64_t dtime;
	int64_t ctime;
	int32_t cpid;
	int32_t lpid;
	uintn_t nattch;
	uintn_t unused[2];
}
#if defined(__arm__)
__attribute__((packed,aligned(4)))
#endif
shm_ds;
#if defined(__arm__)
static_assert(sizeof(shm_ds)==84,"ARM shmid64_ds ABI size mismatch");
#endif

typedef struct shm_segment{
	int32_t key;
	uint32_t mode;
	uint32_t uid,gid,cuid,cgid;
	size_t size;
	file*fo;
	pid_t cpid;
	pid_t lpid;
	int64_t atime;
	int64_t dtime;
	int64_t ctime;
}shm_segment;

/* The namespace owns the tables; the caller's task keeps it alive. */
static ipc_shm_state*shm_state(void){
	ipc_namespace*ns=ipc_current();
	ipc_shm_state*state=ns?&ns->shm:NULL;
	if(ns)ns_put(&ns->ns);
	return state;
}

static int64_t shm_now(void){
	timespec now;
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)!=0)return 0;
	return (int64_t)now.tv_sec;
}

static pid_t shm_pid(void){
	task*current=task_current();
	return current?current->tgid:0;
}

static int shm_id(ipc_shm_state*shm,size_t index){
	return (int)(shm->sequence[index]*IPC_SHM_SEGMENTS_MAX+index);
}

/* The segment an id names, or NULL. The namespace lock is held. */
static shm_segment*shm_find_id_locked(ipc_shm_state*shm,intn_t id,size_t*slot){
	size_t index;
	if(id<0||(uintn_t)id>INT32_MAX)return NULL;
	index=(size_t)id%IPC_SHM_SEGMENTS_MAX;
	if(!shm->table[index]||(size_t)id/IPC_SHM_SEGMENTS_MAX!=shm->sequence[index])return NULL;
	if(slot)*slot=index;
	return shm->table[index];
}

/* Attachments are the file's references beyond the one the segment holds. */
static uint64_t shm_attached(const shm_segment*segment){
	int references=__atomic_load_n(&segment->fo->refcnt,__ATOMIC_RELAXED);
	return references>1?(uint64_t)(references-1):0U;
}

static bool shm_owner(const shm_segment*segment){
	task*current=task_current();
	return current&&(current->euid==segment->uid||current->euid==segment->cuid);
}

static bool shm_access(const shm_segment*segment,unsigned int requested){
	task*current=task_current();
	unsigned int mode=segment->mode;
	if(!current)return false;
	if(shm_owner(segment))mode>>=6;
	else if(task_in_group(current,segment->gid)||task_in_group(current,segment->cgid))mode>>=3;
	/* usersns: namespace-local; this is the owning IPC namespace check. */
	return !(requested&~mode&7)||ns_capable(NULL,NS_CAP_IPC_OWNER);
}

static bool shm_control(const shm_segment*segment){
	/* usersns: namespace-local; this is the owning IPC namespace check. */
	return shm_owner(segment)||ns_capable(NULL,NS_CAP_SYS_ADMIN);
}

static intn_t sys_shmget(uintn_t key_value,uintn_t size,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5){
	int32_t key=(int32_t)key_value;
	shm_segment*segment=NULL;
	ipc_shm_state*shm;
	char name[FILE_NAME_MAX];
	size_t free_slot=IPC_SHM_SEGMENTS_MAX;
	int r;
	(void)a3;(void)a4;(void)a5;
	task*current=task_current();
	if(!current)return -ESRCH;
	if(!(shm=shm_state()))return -ENOSYS;
	if(key!=IPC_PRIVATE){
		spinlock_lock(&shm->lock);
		for(size_t index=0;index<IPC_SHM_SEGMENTS_MAX;index++){
			shm_segment*existing=shm->table[index];
			if(!existing||existing->key!=key)continue;
			if((flags&IPC_CREAT)&&(flags&IPC_EXCL)){
				spinlock_unlock(&shm->lock);
				return -EEXIST;
			}
			if(size>existing->size){
				spinlock_unlock(&shm->lock);
				return -EINVAL;
			}
			if(!shm_access(existing,(flags>>6)|(flags>>3)|flags)){
				spinlock_unlock(&shm->lock);
				return -EACCES;
			}
			r=shm_id(shm,index);
			spinlock_unlock(&shm->lock);
			return r;
		}
		spinlock_unlock(&shm->lock);
		if(!(flags&IPC_CREAT))return -ENOENT;
	}
	if(size==0)return -EINVAL;
#if WORD_SIZE==8
	if(size>SHMEM_SIZE_MAX)return -EINVAL;
#endif
	if(!(segment=zalloc(sizeof(*segment))))return -ENOMEM;
	(void)snprintf(name,sizeof(name),SHM_NAME_PREFIX "%08x",(unsigned)key);
	if((r=shmem_file_create(name,round_up(size,PAGE_SIZE),FILE_READ|FILE_WRITE,&segment->fo))!=0){
		free(segment);
		return -r;
	}
	segment->key=key;
	segment->mode=(uint32_t)(flags&0777U);
	segment->uid=segment->cuid=current->euid;
	segment->gid=segment->cgid=current->egid;
	segment->size=size;
	segment->cpid=shm_pid();
	segment->ctime=shm_now();
	spinlock_lock(&shm->lock);
	for(size_t index=0;index<IPC_SHM_SEGMENTS_MAX;index++){
		/* Another caller may have created the key while the file was built. */
		if(key!=IPC_PRIVATE&&shm->table[index]&&shm->table[index]->key==key){
			spinlock_unlock(&shm->lock);
			file_unref(segment->fo);
			free(segment);
			return (flags&IPC_EXCL)?-EEXIST:-EAGAIN;
		}
		if(!shm->table[index]&&free_slot==IPC_SHM_SEGMENTS_MAX)free_slot=index;
	}
	if(free_slot==IPC_SHM_SEGMENTS_MAX){
		spinlock_unlock(&shm->lock);
		file_unref(segment->fo);
		free(segment);
		return -ENOSPC;
	}
	shm->table[free_slot]=segment;
	r=shm_id(shm,free_slot);
	spinlock_unlock(&shm->lock);
	return r;
}

static intn_t sys_shmat(uintn_t id,uintn_t address,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5){
	task*current=task_current();
	ipc_shm_state*shm;
	shm_segment*segment;
	uint32_t prot=VM_READ;
	size_t length;
	file*fo;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!current||!current->mm)return -ENOMEM;
	if(!(shm=shm_state()))return -ENOSYS;
	if(flags&SHM_RND)address=round_down(address,PAGE_SIZE);
	if(address%PAGE_SIZE)return -EINVAL;
	if(!(flags&SHM_RDONLY))prot|=VM_WRITE;
	if(flags&SHM_EXEC)prot|=VM_EXEC;
	spinlock_lock(&shm->lock);
	if(!(segment=shm_find_id_locked(shm,(intn_t)id,NULL))){
		spinlock_unlock(&shm->lock);
		return -EINVAL;
	}
	unsigned int requested=4|((flags&SHM_RDONLY)?0:2)|((flags&SHM_EXEC)?1:0);
	if(!shm_access(segment,requested)){
		spinlock_unlock(&shm->lock);
		return -EACCES;
	}
	fo=file_ref(segment->fo);
	length=round_up(segment->size,PAGE_SIZE);
	segment->atime=shm_now();
	segment->lpid=shm_pid();
	spinlock_unlock(&shm->lock);
	uint32_t map_flags=VM_SHARED|((flags&SHM_RDONLY)?VM_NOWRITE:0);
	if(address&&(flags&SHM_REMAP))
		r=mm_map_area(current->mm,address,length,prot,map_flags|VM_FIXED,fo,0);
	else{
		r=mm_map_area_unmapped(current->mm,address,length,prot,
			map_flags|(address?VM_FIXED:0),fo,0,&address);
		if(r==EEXIST)r=EINVAL;
	}
	file_unref(fo);
	if(r!=0)return -r;
	return (intn_t)address;
}

static bool shm_attachment(const vm_area*area){
	return area&&area->backing&&shmem_file_is(area->backing)&&
		!strncmp(area->backing->name,SHM_NAME_PREFIX,sizeof(SHM_NAME_PREFIX)-1U);
}

static intn_t sys_shmdt(uintn_t address,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*current=task_current();
	ipc_shm_state*shm;
	mm_struct*mm;
	vm_area*area;
	file*fo;
	uintn_t end;
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!current||!(mm=current->mm))return -ENOMEM;
	if(!(shm=shm_state()))return -ENOSYS;
	if(address%PAGE_SIZE)return -EINVAL;
	spinlock_lock(&mm->lock);
	area=mm_find_area_locked(mm,address);
	if(!shm_attachment(area)||area->start!=address||area->offset!=0){
		spinlock_unlock(&mm->lock);
		return -EINVAL;
	}
	fo=area->backing;
	end=area->end;
	/* mprotect may have split the attachment; take every adjacent piece of it. */
	while((area=mm_find_area_locked(mm,end))&&area->start==end&&area->backing==fo&&
		area->offset==(off_t)(end-address))end=area->end;
	fo=file_ref(fo);
	spinlock_unlock(&mm->lock);
	r=mm_unmap_area(mm,address,end-address);
	spinlock_lock(&shm->lock);
	for(size_t index=0;index<IPC_SHM_SEGMENTS_MAX;index++){
		if(!shm->table[index]||shm->table[index]->fo!=fo)continue;
		shm->table[index]->dtime=shm_now();
		shm->table[index]->lpid=shm_pid();
		break;
	}
	spinlock_unlock(&shm->lock);
	file_unref(fo);
	return r?-r:0;
}

static void shm_fill(ipc_shm_state*shm,const shm_segment*segment,size_t index,shm_ds*ds){
	memzero(ds,sizeof(*ds));
	ds->perm.key=segment->key;
	ds->perm.uid=segment->uid;
	ds->perm.gid=segment->gid;
	ds->perm.cuid=segment->cuid;
	ds->perm.cgid=segment->cgid;
	ds->perm.mode=segment->mode;
	ds->perm.seq=shm->sequence[index];
	ds->segsz=segment->size;
	ds->atime=segment->atime;
	ds->dtime=segment->dtime;
	ds->ctime=segment->ctime;
	ds->cpid=segment->cpid;
	ds->lpid=segment->lpid;
	ds->nattch=shm_attached(segment);
}

static intn_t sys_shmctl(uintn_t id,uintn_t command,uintn_t buffer,uintn_t a3,uintn_t a4,uintn_t a5){
	task*current=task_current();
	ipc_shm_state*shm;
	shm_segment*segment;
	size_t index;
	shm_ds ds;
	file*fo;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!current||!current->mm)return -ENOMEM;
	if(!(shm=shm_state()))return -ENOSYS;
	command&=~(uintn_t)IPC_64;
	switch(command){
	case IPC_STAT:
	case SHM_STAT:
	case SHM_STAT_ANY:
		if(!buffer)return -EFAULT;
		spinlock_lock(&shm->lock);
		/* SHM_STAT takes a slot index and answers with that slot's id. */
		if(command!=IPC_STAT){
			if(id>=IPC_SHM_SEGMENTS_MAX||!shm->table[id]){
				spinlock_unlock(&shm->lock);
				return -EINVAL;
			}
			index=id;
			segment=shm->table[index];
		}else if(!(segment=shm_find_id_locked(shm,(intn_t)id,&index))){
			spinlock_unlock(&shm->lock);
			return -EINVAL;
		}
		if(command!=SHM_STAT_ANY&&!shm_access(segment,4)){
			spinlock_unlock(&shm->lock);
			return -EACCES;
		}
		shm_fill(shm,segment,index,&ds);
		r=command==IPC_STAT?0:shm_id(shm,index);
		spinlock_unlock(&shm->lock);
		if(mm_copy_to_user(current->mm,buffer,&ds,sizeof(ds))!=0)return -EFAULT;
		return r;
	case IPC_SET:
		if(!buffer)return -EFAULT;
		if(mm_copy_from_user(current->mm,&ds,buffer,sizeof(ds))!=0)return -EFAULT;
		spinlock_lock(&shm->lock);
		if(!(segment=shm_find_id_locked(shm,(intn_t)id,NULL))){
			spinlock_unlock(&shm->lock);
			return -EINVAL;
		}
		if(!shm_control(segment)){
			spinlock_unlock(&shm->lock);
			return -EPERM;
		}
		if(ds.perm.uid==UINT32_MAX||ds.perm.gid==UINT32_MAX){
			spinlock_unlock(&shm->lock);
			return -EINVAL;
		}
		segment->uid=ds.perm.uid;
		segment->gid=ds.perm.gid;
		segment->mode=(segment->mode&~0777U)|(ds.perm.mode&0777U);
		segment->ctime=shm_now();
		spinlock_unlock(&shm->lock);
		return 0;
	case IPC_RMID:
		spinlock_lock(&shm->lock);
		if(!(segment=shm_find_id_locked(shm,(intn_t)id,&index))){
			spinlock_unlock(&shm->lock);
			return -EINVAL;
		}
		if(!shm_control(segment)){
			spinlock_unlock(&shm->lock);
			return -EPERM;
		}
		shm->table[index]=NULL;
		shm->sequence[index]++;
		spinlock_unlock(&shm->lock);
		/* Attachments keep their own file references and so their memory. */
		fo=segment->fo;
		free(segment);
		file_unref(fo);
		return 0;
	case SHM_LOCK:
	case SHM_UNLOCK:
		/* Nothing here is ever swapped, so every segment is already resident. */
		spinlock_lock(&shm->lock);
		segment=shm_find_id_locked(shm,(intn_t)id,NULL);
		r=segment?0:EINVAL;
		/* usersns: namespace-local; this is the owning IPC namespace check. */
		if(segment&&!ns_capable(NULL,NS_CAP_IPC_LOCK)){
			uint64_t limit=current->rlimits[TASK_RLIMIT_MEMLOCK].cur;
			if(!shm_owner(segment)||(command==SHM_LOCK&&!limit))r=EPERM;
			else if(command==SHM_LOCK&&round_up(segment->size,PAGE_SIZE)>limit)r=ENOMEM;
		}
		spinlock_unlock(&shm->lock);
		return r?-r:0;
	default:
		return -EINVAL;
	}
}

void ipc_shm_release(ipc_namespace*ns){
	ipc_shm_state*shm;
	if(!ns)return;
	shm=&ns->shm;
	for(size_t i=0;i<IPC_SHM_SEGMENTS_MAX;i++){
		shm_segment*segment;
		spinlock_lock(&shm->lock);
		segment=shm->table[i];
		shm->table[i]=NULL;
		spinlock_unlock(&shm->lock);
		if(!segment)continue;
		shm->sequence[i]++;
		file_unref(segment->fo);
		free(segment);
	}
}

REGISTER_SYSCALL(shmget,SYS_shmget,"shmget",sys_shmget);
REGISTER_SYSCALL(shmat,SYS_shmat,"shmat",sys_shmat);
REGISTER_SYSCALL(shmdt,SYS_shmdt,"shmdt",sys_shmdt);
REGISTER_SYSCALL(shmctl,SYS_shmctl,"shmctl",sys_shmctl);
