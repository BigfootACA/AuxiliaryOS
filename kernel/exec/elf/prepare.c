/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"elf_loader.h"
#include<kernel/core/spinlock.h>
#include<kernel/mm/vma.h>
#include<kernel/task/elf_load.h>

int elf_loader_prepare(exec_loader*ld,const exec_request*request,exec_image*image){
	int r;
	elf_aux_info aux={0};
	if(unlikely(!ld||!ld->file||!request||!image))RET(EINVAL);
	if(unlikely(!(image->mm=mm_new())))RET(ENOMEM);
	image->type=ld->exec;
	aux.execfn=request->path;
	CHKRET(elf_load(ld->file,image->mm,&image->entry,&aux));
	r=elf_setup_stack_args(image->mm,&image->stack,request->argv,request->envp,&aux);
	if(r!=0)RET(r);
	image->args[0]=image->stack;
	return 0;
}
