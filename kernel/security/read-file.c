/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/fs/filesystem.h>
#include <kernel/security/security.h>
#include <kernel/security/read-file.h>
#include <kernel/mm/memory.h>

int security_read_file_all(struct file *file,unsigned id,void **data,size_t *size)
{
	file_read_guard *guard=NULL;
	*data=NULL;*size=0;
	int error=file_read_guard_acquire(file,&guard);
	if(!error)error=security_kernel_read_file(file,id,true);
	if(!error)error=file_read_all(file,data,size);
	if(!error)error=security_kernel_post_read_file(file,*data,*size,id);
	file_read_guard_release(guard);
	if(error&&*data){mm_mem_free(*data);*data=NULL;*size=0;}
	return error;
}
