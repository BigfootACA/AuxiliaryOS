#include"elf_loader.h"

int elf_loader_init(exec_loader*ld){
	struct elf_loader*el;
	if(unlikely(!ld||!ld->hand||ld->userdata))RET(EINVAL);
	if(!(el=mm_mem_alloc(sizeof(struct elf_loader))))RET(ENOMEM);
	memset(el,0,sizeof(struct elf_loader));
	ld->userdata=el;
	return 0;
}

int elf_loader_fini(exec_loader*ld){
	if(unlikely(!ld||!ld->hand||!ld->userdata))RET(EINVAL);
	struct elf_loader*el=ld->userdata;
	mm_mem_free(el);
	return 0;
}
