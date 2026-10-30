/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<context.h>
#include"../task.h"
#include<platform.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/fd.h>

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static intn_t sys_brk(uintn_t addr,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	uintn_t old,want;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	old=mm->brk_end;
	if(addr==0)return (intn_t)old;
	want=round_up(addr,PAGE_SIZE);
	if(want<mm->brk_start)return (intn_t)old;
	if(want>=VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE)return (intn_t)old;
	if(want>old){
		if(mm_map_area(mm,old,want-old,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)!=0)return (intn_t)old;
	}else if(want<old&&mm_unmap_area(mm,want,old-want))return (intn_t)old;
	mm->brk_end=want;
	return (intn_t)want;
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
	if(has_bit(flags,MAP_ANONYMOUS))vmflags|=VM_ANON;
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
		if(has_bit(flags,MAP_SHARED)&&has_bit(prot,PROT_WRITE)&&!has_bit(backing->flags,FILE_WRITE)){
			file_unref(backing);
			return -EACCES;
		}
		if(off%PAGE_SIZE){
			file_unref(backing);
			return -EINVAL;
		}
		fs_driver*drv=backing->ops?NULL:(backing->fs?backing->fs->drv:NULL);
		if(drv&&drv->no_shared_write_mmap&&has_bit(flags,MAP_SHARED)){
			if(has_bit(prot,PROT_WRITE)){
				file_unref(backing);
				return -ENOTSUP;
			}
			vmflags|=VM_NOWRITE;
		}
	}
	vmflags|=has_bit(flags,MAP_SHARED)?VM_SHARED:VM_PRIVATE;
	// what could not be mapped writable cannot be made writable later either
	if(backing&&has_bit(flags,MAP_SHARED)&&!has_bit(backing->flags,FILE_WRITE))vmflags|=VM_NOWRITE;
	if(has_bit(flags,MAP_FIXED))vmflags|=VM_FIXED;
	if(backing&&backing->ops&&backing->ops->map_user){
		if(!has_bit(flags,MAP_FIXED)){
			r=mm_map_area_unmapped(mm,addr,len,0,VM_PRIVATE|VM_ANON,NULL,0,&addr);
			if(r){file_unref(backing);return -r;}
			reserved=true;
		}
		r=backing->ops->map_user(backing,mm,addr,(off_t)off,len,prot_of(prot),vmflags|(reserved?VM_FIXED:0));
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
	result=mm_remap_area(mm,addr,old,new,has_bit(flags,1));
	return result?(intn_t)result:-ENOMEM;
}

static intn_t sys_mprotect(uintn_t addr,uintn_t len,uintn_t prot,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0||addr%PAGE_SIZE)return -EINVAL;
	r=mm_protect_area(mm,addr,len,prot_of(prot));
	return r==0?0:-r;
}

REGISTER_SYSCALL(brk,SYS_brk,"brk",sys_brk);
REGISTER_SYSCALL(mmap,SYS_mmap,"mmap",sys_mmap);
REGISTER_SYSCALL(munmap,SYS_munmap,"munmap",sys_munmap);
REGISTER_SYSCALL(mremap,SYS_mremap,"mremap",sys_mremap);
REGISTER_SYSCALL(mprotect,SYS_mprotect,"mprotect",sys_mprotect);
