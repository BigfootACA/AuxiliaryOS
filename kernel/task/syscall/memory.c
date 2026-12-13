/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>
#include<kernel/fs/filesystem.h>
#include<kernel/security/security.h>
#include<kernel/fs/perm.h>
#include<kernel/fs/tmpfs.h>
#include <kernel/ns/capable.h>
#include"../../mm/vma/vma-private.h"

extern void mm_vma_test_note_area_access(mm_struct*mm);

#ifdef CONFIG_FULL_SELFTEST
static int mprotect_drop_test_error;

void mm_mprotect_test_set_drop_error(int error)
{
	mprotect_drop_test_error = error;
}
#endif

#define MS_ASYNC      1
#define MS_INVALIDATE 2
#define MS_SYNC       4
#define MCL_CURRENT   1
#define MCL_FUTURE    2
#define MCL_ONFAULT   4
#define MADV_NORMAL     0
#define MADV_RANDOM     1
#define MADV_SEQUENTIAL 2
#define MADV_WILLNEED   3
#define MADV_DONTNEED   4
#define MADV_FREE       8
#define MADV_REMOVE     9
#define MADV_DONTFORK   10
#define MADV_DOFORK     11
#define MADV_HUGEPAGE   14
#define MADV_NOHUGEPAGE 15
#define MADV_DONTDUMP   16
#define MADV_DODUMP     17
#define MADV_WIPEONFORK 18
#define MADV_KEEPONFORK 19
#define MADV_COLD       20
#define MADV_PAGEOUT    21
#define MADV_POPULATE_READ  22
#define MADV_POPULATE_WRITE 23
#define MLOCK_ONFAULT 1

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static intn_t sys_brk(uintn_t addr,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	return (intn_t)mm_adjust_brk(mm,addr);
}

static uint32_t prot_of(uintn_t prot){
	uint32_t value=0;
	if(has_bit(prot,PROT_READ))value|=VM_READ;
	if(has_bit(prot,PROT_WRITE))value|=VM_WRITE;
	if(has_bit(prot,PROT_EXEC))value|=VM_EXEC;
	return value;
}

static intn_t sys_mmap(uintn_t addr,uintn_t len,uintn_t prot,uintn_t flags,uintn_t fd,uintn_t off){
	int r;
	mm_struct*mm;
	file*backing=NULL;
	uint32_t vmflags=0;
	bool reserved=false;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0)return -EINVAL;
	if(has_bit(flags,MAP_ANONYMOUS)){
		vmflags|=VM_ANON;
		off=0;
		if(has_bit(flags,MAP_SHARED)&&
			(r=tmpfs_create_anon_file((size_t)len,&backing))!=0)
			return -r;
	}
	else{
		if(!(backing=fd_get((int)fd)))return -EBADF;
		if(backing->type==FILE_FOLDER){
			file_unref(backing);
			return -ENODEV;
		}
		if(!has_bit(backing->flags,FILE_READ)){
			file_unref(backing);
			return -EACCES;
		}
		if(backing->type==FILE_NORMAL&&(file_mount_flags(backing)&MS_NOEXEC)){
			if(has_bit(prot,PROT_EXEC)){
				file_unref(backing);
				return -EPERM;
			}
			vmflags|=VM_NOEXEC;
		}
		if(has_bit(flags,MAP_SHARED)&&has_bit(prot,PROT_WRITE)&&!has_bit(backing->flags,FILE_WRITE)){
			file_unref(backing);
			return -EACCES;
		}
		if (backing->type == FILE_NORMAL && has_bit(flags, MAP_SHARED) &&
		    has_bit(prot, PROT_WRITE) &&
		    (file_mount_flags(backing) & MS_RDONLY)) {
			file_unref(backing);
			return -EROFS;
		}
		if(off%PAGE_SIZE){
			file_unref(backing);
			return -EINVAL;
		}
		if(has_bit(flags,MAP_SHARED)){
			fs_driver*drv=backing->ops?NULL:(backing->fs?backing->fs->drv:NULL);
			bool mapped=backing->ops?
				(backing->ops->map_user||backing->ops->map):(drv&&drv->fs_map);
			if(has_bit(prot,PROT_WRITE)&&!mapped){
				file_unref(backing);
				return -ENODEV;
			}
			if(!mapped)vmflags|=VM_NOWRITE;
		}
	}
	if((r=security_mmap_file(backing,prot,flags))){file_unref(backing);return -r;}
	vmflags|=has_bit(flags,MAP_SHARED)?VM_SHARED:VM_PRIVATE;
	// what could not be mapped writable cannot be made writable later either
	if(backing&&has_bit(flags,MAP_SHARED)&&!has_bit(backing->flags,FILE_WRITE))vmflags|=VM_NOWRITE;
	if(backing&&!has_bit(flags,MAP_ANONYMOUS)&&has_bit(flags,MAP_SHARED)&&
		has_bit(backing->flags,FILE_WRITE)&&backing->type==FILE_NORMAL){
		file_perm_change*change=file_perm_change_begin(backing);
		if(!change){file_unref(backing);return -ENOMEM;}
		r = file_drop_privs_locked(backing);
		file_perm_change_end(change);
		if(r){file_unref(backing);return -r;}
	}
	if(has_bit(flags,MAP_FIXED))vmflags|=VM_FIXED;
	if(backing&&backing->ops&&backing->ops->map_user){
		if((r=mm_future_lock_check(mm,len))!=0){
			file_unref(backing);
			return -r;
		}
		if(!has_bit(flags,MAP_FIXED)){
			r=mm_map_area_unmapped_reserved(
				mm,addr,len,0,VM_PRIVATE|VM_ANON,NULL,0,&addr
			);
			if(r){file_unref(backing);return -r;}
			reserved=true;
		}
		r=backing->ops->map_user(backing,mm,addr,(off_t)off,len,prot_of(prot),vmflags|(reserved?VM_FIXED:0));
		if(!r)r=mm_future_lock_area(mm,addr,len);
		if(r&&reserved)mm_unmap_area(mm,addr,len);
	}else if(has_bit(flags,MAP_FIXED))r=mm_map_area(mm,addr,len,prot_of(prot),vmflags,backing,(off_t)off);
	else r=mm_map_area_unmapped(mm,addr,len,prot_of(prot),vmflags,backing,(off_t)off,&addr);
	if(backing)file_unref(backing);
	if(r!=0)return -r;
	return (intn_t)round_down(addr,PAGE_SIZE);
}

static intn_t sys_munmap(uintn_t addr,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0)return -EINVAL;
	int result=mm_unmap_area(mm,addr,len);
	return result?-result:0;
}

static intn_t sys_mremap(uintn_t addr,uintn_t old,uintn_t new,uintn_t flags,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	uintn_t result;
	(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(old==0||new==0)return -EINVAL;
	if(flags&~(uintn_t)1)return -EINVAL;
	result=mm_remap_area(mm,addr,old,new,has_bit(flags,1));
	return result?(intn_t)result:-ENOMEM;
}

static int mprotect_drop_shared_privs(mm_struct *mm, uintn_t start, size_t len)
{
	uintn_t end = start + len, cur = start, next;
	vm_area *area;

	if (end < start)
		return SETERR(EINVAL);
	for (cur = start; cur < end; cur = next) {
		file *backing = NULL;
		file_perm_change *change = NULL;
		int r;

		spinlock_lock(&mm->lock);
		area = mm_find_area_locked(mm, cur);
		if (!area || area->start > cur) {
			spinlock_unlock(&mm->lock);
			return SETERR(ENOMEM);
		}
		next = MIN(area->end, end);
		if ((area->flags & VM_SHARED) && area->backing &&
		    area->backing->type == FILE_NORMAL)
			backing = file_ref(area->backing);
		spinlock_unlock(&mm->lock);
		if (!backing)
			continue;
#ifdef CONFIG_FULL_SELFTEST
		if (mprotect_drop_test_error)
			r = mprotect_drop_test_error;
		else
#endif
		{
			change = file_perm_change_begin(backing);
			if (!change) {
				r = ENOMEM;
			} else {
				r = file_drop_privs_locked(backing);
				file_perm_change_end(change);
			}
		}
		file_unref(backing);
		if (r)
			return r;
	}
	return 0;
}

static int mprotect_shared_mount_policy(mm_struct *mm, uintn_t start,
					 size_t len)
{
	uintn_t end = start + len, cur = start, next;
	vm_area *area;

	if (end < start)
		return SETERR(EINVAL);
	for (cur = start; cur < end; cur = next) {
		spinlock_lock(&mm->lock);
		area = mm_find_area_locked(mm, cur);
		if (!area || area->start > cur) {
			spinlock_unlock(&mm->lock);
			return SETERR(ENOMEM);
		}
		next = MIN(area->end, end);
		if (area->flags & VM_NOWRITE) {
			spinlock_unlock(&mm->lock);
			return SETERR(EACCES);
		}
		if ((area->flags & VM_SHARED) && area->backing &&
		    area->backing->type == FILE_NORMAL &&
		    (file_mount_flags(area->backing) & MS_RDONLY)) {
			spinlock_unlock(&mm->lock);
			return SETERR(EROFS);
		}
		spinlock_unlock(&mm->lock);
	}
	return 0;
}

static intn_t sys_mprotect(uintn_t addr,uintn_t len,uintn_t prot,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0||addr%PAGE_SIZE)return -EINVAL;
	if (prot & PROT_WRITE) {
		r = mprotect_shared_mount_policy(mm, addr, len);
		if (r)
			return -r;
	}
	if((r=security_file_mprotect(mm,addr,len,prot)))return -r;
	if (prot & PROT_WRITE) {
		r = mprotect_drop_shared_privs(mm, addr, len);
		if (r)
			return -r;
	}
	r = mm_protect_area(mm, addr, len, prot_of(prot));
	if (r != 0)
		return -r;
	return 0;
}

static bool range_mapped(mm_struct*mm,uintn_t start,uintn_t end){
	uintn_t cur,next;
	if(!mm)return false;
	for(cur=start;cur<end;cur=next){
		spinlock_lock(&mm->lock);
		vm_area*area=mm_find_area_locked(mm,cur);
		mm_vma_test_note_area_access(mm);
		if(!area||area->start>cur||area->end<=cur){
			spinlock_unlock(&mm->lock);
			return false;
		}
		next=area->end;
		spinlock_unlock(&mm->lock);
	}
	return true;
}

static intn_t sys_msync(
	uintn_t addr,uintn_t len,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	vm_area*area;
	file*backing;
	uintn_t end,cur,next;
	int r=0;
	(void)a3;(void)a4;(void)a5;
	if(!mm||addr%PAGE_SIZE||len>UINTN_MAX-addr)return -EINVAL;
	if(flags&~((uintn_t)(MS_ASYNC|MS_INVALIDATE|MS_SYNC)))return -EINVAL;
	if((flags&MS_ASYNC)&&(flags&MS_SYNC))return -EINVAL;
	if(!len)return 0;
	end=round_up(addr+len,PAGE_SIZE);
	if(!range_mapped(mm,addr,end))return -ENOMEM;
	if(!(flags&MS_SYNC))return 0;
	for(cur=addr;cur<end;cur=next){
		bool sync;
		off_t start,finish;
		spinlock_lock(&mm->lock);
		area=mm_find_area_locked(mm,cur);
		mm_vma_test_note_area_access(mm);
		if(!area||area->start>cur||area->end<=cur){
			spinlock_unlock(&mm->lock);
			return -ENOMEM;
		}
		next=MIN(area->end,end);
		sync=area->backing&&(area->flags&VM_SHARED)&&!(area->flags&VM_PFNMAP);
		if(sync&&((cur-area->start)>INT64_MAX||(next-cur-1)>INT64_MAX||
			(uint64_t)area->offset>INT64_MAX-(cur-area->start)||
			(uint64_t)area->offset+(cur-area->start)>INT64_MAX-(next-cur-1))){
			spinlock_unlock(&mm->lock);
			return -EOVERFLOW;
		}
		start=sync?area->offset+(off_t)(cur-area->start):0;
		finish=sync?start+(off_t)(next-cur-1):0;
		backing=sync?file_ref(area->backing):NULL;
		spinlock_unlock(&mm->lock);
		if(sync&&!backing)return -EBADF;
		if(!backing)continue;
		r=file_fsync(backing,start,finish,false);
		file_unref(backing);
		if(r)return -r;
	}
	return 0;
}

static bool memlock_unrestricted(void){
	task*t=task_current();
	return !t || task_capable(t, NS_CAP_IPC_LOCK);
}

static uint64_t memlock_limit_pages(void){
	task*t=task_current();
	return t?t->rlimits[TASK_RLIMIT_MEMLOCK].cur/PAGE_SIZE:0;
}

static int memlock_area_check(mm_struct*mm,uintn_t start,size_t len){
	size_t pages,locked;
	uint64_t limit;
	if(memlock_unrestricted())return 0;
	if(!(limit=memlock_limit_pages()))return EPERM;
	if(len>UINTN_MAX-(PAGE_SIZE-1))return EINVAL;
	pages=round_up(len,PAGE_SIZE)/PAGE_SIZE;
	locked=pages+mm_locked_pages(mm);
	/* Pages already locked in the range are not charged a second time. */
	if(locked>limit)locked-=mm_locked_pages_in_range(mm,start,len);
	return locked>limit?ENOMEM:0;
}

static int memlock_all_check(mm_struct*mm,uintn_t flags){
	uint64_t limit;
	if(memlock_unrestricted())return 0;
	if(!(limit=memlock_limit_pages()))return EPERM;
	if((flags&MCL_CURRENT)&&mm_virtual_pages(mm)>limit)return ENOMEM;
	return 0;
}

static intn_t sys_mlock(
	uintn_t addr,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||addr%PAGE_SIZE)return -EINVAL;
	if(!len)return 0;
	if((r=memlock_area_check(mm,addr,(size_t)len))!=0)return -r;
	return -mm_lock_area(mm,addr,(size_t)len,true,true);
}

static intn_t sys_munlock(
	uintn_t addr,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||addr%PAGE_SIZE)return -EINVAL;
	if(!len)return 0;
	return -mm_lock_area(mm,addr,(size_t)len,false,false);
}

static intn_t sys_mlock2(
	uintn_t addr,uintn_t len,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	int r;
	(void)a3;(void)a4;(void)a5;
	if(flags&~(uintn_t)MLOCK_ONFAULT)return -EINVAL;
	if(!mm||addr%PAGE_SIZE)return -EINVAL;
	if(!len)return 0;
	if((r=memlock_area_check(mm,addr,(size_t)len))!=0)return -r;
	// MLOCK_ONFAULT locks as pages arrive instead of faulting them in now
	return -mm_lock_area(mm,addr,(size_t)len,true,!(flags&MLOCK_ONFAULT));
}

static intn_t sys_mlockall(
	uintn_t flags,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!(flags&(MCL_CURRENT|MCL_FUTURE)))return -EINVAL;
	if(flags&~((uintn_t)(MCL_CURRENT|MCL_FUTURE|MCL_ONFAULT)))return -EINVAL;
	if((r=memlock_all_check(mm,flags))!=0)return -r;
	return -mm_lock_all(
		mm,flags&MCL_CURRENT,flags&MCL_FUTURE,true,flags&MCL_ONFAULT
	);
}

static intn_t sys_munlockall(
	uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EINVAL;
	return -mm_lock_all(mm,true,false,false,false);
}

static intn_t sys_mincore(
	uintn_t addr,uintn_t len,uintn_t vec,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	unsigned char*pages=NULL;
	size_t count;
	uintn_t end;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!mm||!vec||addr%PAGE_SIZE||len>UINTN_MAX-addr)return -EINVAL;
	if(!len)return 0;
	end=round_up(addr+len,PAGE_SIZE);
	count=(size_t)((end-addr)/PAGE_SIZE);
	if(count>1024*1024)return -ENOMEM;
	if(!(pages=zalloc(count)))return -ENOMEM;
	r=mm_mincore_pages(mm,addr,len,pages);
	if(!r&&mm_copy_to_user(mm,vec,pages,count))r=EFAULT;
	free(pages);
	return r?-r:0;
}

/* Every region in the range is private anonymous memory. */
static bool range_private_anon(mm_struct*mm,uintn_t start,uintn_t end){
	vm_area*a;
	uintn_t cursor;
	bool ok=true;
	spinlock_lock(&mm->lock);
	for(cursor=start;cursor<end;cursor=a->end){
		a=mm_find_area_locked(mm,cursor);
		if(!a||a->start>cursor||!has_bit(a->flags,VM_ANON)||
			has_bit(a->flags,VM_SHARED)){
			ok=false;
			break;
		}
	}
	spinlock_unlock(&mm->lock);
	return ok;
}

static int set_range_flag(
	mm_struct*mm,uintn_t start,uintn_t end,uint32_t flag,bool set
){
	list*l;
	uintn_t cursor;
	vm_area*a;
	int r;
	spinlock_lock(&mm->lock);
	for(cursor=start;cursor<end;cursor=a->end){
		a=mm_find_area_locked(mm,cursor);
		mm_vma_test_note_area_access(mm);
		if(!a||a->start>cursor||a->end<=cursor){
			spinlock_unlock(&mm->lock);
			return ENOMEM;
		}
	}
	/* Fork advice is range-scoped, so split before changing VMA flags. */
	a=mm_find_area_locked(mm,start);
	if(!a){
		spinlock_unlock(&mm->lock);
		return ENOMEM;
	}
	if((r=split_area_locked(mm,a,start))!=0){
		spinlock_unlock(&mm->lock);
		return r;
	}
	a=mm_find_area_locked(mm,end-1);
	if(!a){
		spinlock_unlock(&mm->lock);
		return ENOMEM;
	}
	if((r=split_area_locked(mm,a,end))!=0){
		spinlock_unlock(&mm->lock);
		return r;
	}
	if((l=list_first(mm->areas)))do{
		container_val(a,l,vm_area,node);
		if(a->end<=start||a->start>=end)continue;
		if(set)mm_area_flags_locked(mm,a,a->flags|flag);
		else mm_area_flags_locked(mm,a,a->flags&~flag);
	}while((l=list_next(l)));
	spinlock_unlock(&mm->lock);
	return 0;
}

static intn_t sys_madvise(
	uintn_t addr,uintn_t len,uintn_t advice,uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	uintn_t end;
	int r=0;
	(void)a3;(void)a4;(void)a5;
	if(!mm||addr%PAGE_SIZE||len>UINTN_MAX-addr)return -EINVAL;
	if(!len)return 0;
	end=round_up(addr+len,PAGE_SIZE);
	if(!range_mapped(mm,addr,end))return -ENOMEM;
	switch((int)advice){
		/* Placement and reclaim hints, which this VM has no policy for. */
		case MADV_NORMAL:case MADV_RANDOM:case MADV_SEQUENTIAL:
		case MADV_WILLNEED:case MADV_COLD:case MADV_PAGEOUT:
			return 0;
		case MADV_DONTFORK:case MADV_DOFORK:
			r=set_range_flag(mm,addr,end,
				VM_DONTFORK,advice==MADV_DONTFORK?1:0);
			break;
		case MADV_WIPEONFORK:case MADV_KEEPONFORK:
			if(!range_private_anon(mm,addr,end))return -EINVAL;
			r=set_range_flag(mm,addr,end,
				VM_WIPEONFORK,advice==MADV_WIPEONFORK?1:0);
			break;
		/* No transparent huge pages and no core-dump writer to honour these. */
		case MADV_HUGEPAGE:case MADV_NOHUGEPAGE:
		case MADV_DONTDUMP:case MADV_DODUMP:
			return -ENOSYS;
		case MADV_DONTNEED:
			r=mm_discard_area(mm,addr,(size_t)len);
			break;
		case MADV_POPULATE_READ:
			r=mm_populate_area(mm,addr,(size_t)len);
			break;
		/* Lazy-free and write population need reclaim/COW state we lack. */
		case MADV_FREE:case MADV_POPULATE_WRITE:
			return -ENOSYS;
		case MADV_REMOVE:return -EOPNOTSUPP;
		default:return -EINVAL;
	}
	return r?-r:0;
}

REGISTER_SYSCALL(brk,SYS_brk,"brk",sys_brk);
REGISTER_SYSCALL(mmap,SYS_mmap,"mmap",sys_mmap);
REGISTER_SYSCALL(munmap,SYS_munmap,"munmap",sys_munmap);
REGISTER_SYSCALL(mremap,SYS_mremap,"mremap",sys_mremap);
REGISTER_SYSCALL(mprotect,SYS_mprotect,"mprotect",sys_mprotect);
REGISTER_SYSCALL(msync,SYS_msync,"msync",sys_msync);
REGISTER_SYSCALL(mlock,SYS_mlock,"mlock",sys_mlock);
REGISTER_SYSCALL(munlock,SYS_munlock,"munlock",sys_munlock);
REGISTER_SYSCALL(mlock2,SYS_mlock2,"mlock2",sys_mlock2);
REGISTER_SYSCALL(mlockall,SYS_mlockall,"mlockall",sys_mlockall);
REGISTER_SYSCALL(munlockall,SYS_munlockall,"munlockall",sys_munlockall);
REGISTER_SYSCALL(mincore,SYS_mincore,"mincore",sys_mincore);
REGISTER_SYSCALL(madvise,SYS_madvise,"madvise",sys_madvise);
