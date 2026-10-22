/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * memfd_create(2): an anonymous, growable shared memory file. It starts empty
 * and is sized with ftruncate() or write(); its descriptor can be passed over
 * SCM_RIGHTS and mapped MAP_SHARED by every process that holds it. With
 * MFD_ALLOW_SEALING it takes F_ADD_SEALS for its size, F_SEAL_SHRINK and
 * F_SEAL_GROW, and F_SEAL_SEAL; without, it is sealed against them all.
 */

#include<errno.h>
#include<defines.h>
#include<fcntl.h>
#include<string.h>
#include"../../task/task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>

#define MFD_CLOEXEC 0x0001U
#define MFD_ALLOW_SEALING 0x0002U
#define MFD_HUGETLB 0x0004U
#define MFD_NOEXEC_SEAL 0x0008U
#define MFD_EXEC 0x0010U
/* Linux limits the name to 249 bytes so that "memfd:" fits in NAME_MAX. */
#define MFD_NAME_MAX 249U

static intn_t sys_memfd_create(uintn_t name_address,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	char name[MFD_NAME_MAX+1U],label[FILE_NAME_MAX];
	task*current=task_current();
	file*fo=NULL;
	int r,fd;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!current||!current->mm)return -ENOMEM;
	if(flags&~(uintn_t)(MFD_CLOEXEC|MFD_ALLOW_SEALING|MFD_HUGETLB|MFD_NOEXEC_SEAL|MFD_EXEC))return -EINVAL;
	if(flags&MFD_HUGETLB)return -EINVAL;
	if((flags&MFD_NOEXEC_SEAL)&&(flags&MFD_EXEC))return -EINVAL;
	memzero(name,sizeof(name));
	if(!name_address)return -EFAULT;
	if((r=mm_copy_str_from_user(current->mm,name,name_address,sizeof(name)))!=0)
		return r==ENAMETOOLONG?-EINVAL:-r;
	(void)snprintf(label,sizeof(label),"memfd:%s",name);
	if((r=shmem_file_create(label,0,FILE_READ|FILE_WRITE,&fo))!=0)return -r;
	if(flags&MFD_ALLOW_SEALING)shmem_allow_sealing(fo);
	/* The descriptor takes over this reference. */
	if((fd=fd_install(fo,0,(flags&MFD_CLOEXEC)?FD_CLOEXEC:0))<0)file_unref(fo);
	return fd;
}

REGISTER_SYSCALL(memfd_create,SYS_memfd_create,"memfd_create",sys_memfd_create);
