#include"elf_loader.h"

REGISTER_EXEC_HANDLER(elf){
	.name="elf",
	.init=elf_loader_init,
	.fini=elf_loader_fini,
	.load_head=elf_loader_load_head,
	.probe=elf_loader_probe,
	.prepare=elf_loader_prepare,
};
