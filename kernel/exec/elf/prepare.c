/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"elf_loader.h"
#include<kernel/core/spinlock.h>
#include<kernel/mm/vma.h>
#include<kernel/task/elf_load.h>
#include<kernel/task/task.h>

int elf_loader_prepare(exec_loader*ld,const exec_request*request,exec_image*image){
	int r;
	elf_aux_info aux={0};
	task*t=task_current();
	if(unlikely(!ld||!ld->file||!request||!image))RET(EINVAL);
	if(unlikely(!(image->mm=mm_new())))RET(ENOMEM);
	image->type=ld->exec;
	aux.execfn=request->path;
	// the ids it will run with, its set-id bits settled already, and whether they are more than it was run with
	if(t){
		aux.uid=t->uid,aux.gid=t->gid;
		aux.euid=image->set_uid?image->uid:t->euid;
		aux.egid=image->set_gid?image->gid:t->egid;
		aux.secure=aux.euid!=aux.uid||aux.egid!=aux.gid;
		aux.secure = aux.secure || image->role_secure || image->secureexec || image->caps_secure;
		aux.trusted_interp=image->role_secure||image->secureexec;
		/* Our signal frame fits within the architecture's guaranteed minimum. */
		#if defined(__aarch64__)
		aux.at_minsigstksz=5120;
		#elif defined(__riscv)
		aux.at_minsigstksz=8192;
		#else
		aux.at_minsigstksz=8192;
		#endif
	}
	CHKRET(elf_load(ld->file,image->mm,&image->entry,&aux));
	r=elf_setup_stack_args(image->mm,&image->stack,request->argv,request->envp,&aux);
	if(r!=0)RET(r);
	/* Linux enters at _start with the rtld_fini argument cleared. */
	image->args[0]=0;
	return 0;
}
