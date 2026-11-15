/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"linux-private.h"
#include<kernel/task/fd.h>

int kexec_linux_input_open(int descriptor,unsigned id,kexec_linux_input*out){
	if(!out)return EINVAL;
	*out=(kexec_linux_input){0};
	file*input=fd_get(descriptor);
	if(!input)return EBADF;
	size_t size=0;
	int error=0;
	file_read_guard*guard=NULL;
	void*data=NULL;
	if(!(input->flags&FILE_READ))error=EBADF;
	else if(input->type!=FILE_NORMAL)error=EINVAL;
	else if(!(error=file_read_guard_acquire(input,&guard))&&!(error=file_get_size(input,&size))){
		if(!size)error=EINVAL;
		else if(size>INT_MAX||size>kexec_plan_staging_limit())error=EFBIG;
	}
	if(!error)error=security_kernel_read_file(input,id,true);
	if(!error&&!(data=mm_mem_alloc(size)))error=ENOMEM;
	if(!error)error=file_pread(input,0,data,size);
	if(!error)error=security_kernel_post_read_file(input,data,size,id);
	if(error){
		if(data)mm_mem_free(data);
		file_read_guard_release(guard);
		file_unref(input);
		return error;
	}
	*out=(kexec_linux_input){.fo=input,.guard=guard,.data=data,.size=size};
	return 0;
}

int kexec_linux_input_read(void*context,size_t offset,void*buffer,size_t length){
	kexec_linux_input*input=context;
	if(offset>input->size||length>input->size-offset)return EINVAL;
	memcpy(buffer,(char*)input->data+offset,length);
	return 0;
}

void kexec_linux_input_close(kexec_linux_input*input){
	if(!input)return;
	file_read_guard_release(input->guard);
	if(input->data)mm_mem_free(input->data);
	if(input->fo)file_unref(input->fo);
	*input=(kexec_linux_input){0};
}
