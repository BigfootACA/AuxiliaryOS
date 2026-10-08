#include"elf_loader.h"

int elf_loader_load_head(exec_loader*ld){
	void*eptr;
	size_t elen;
	char ident[EI_NIDENT];
	if(unlikely(!ld||!ld->file))RET(EINVAL);
	if(unlikely(!ld->hand||!ld->userdata))RET(EINVAL);
	struct elf_loader*el=ld->userdata;
	CHKRET(file_pread(ld->file,0,ident,sizeof(ident)));
	if(unlikely(memcmp(ident,ELFMAG,SELFMAG)!=0)){
		log_verb("loading target magic mismatch");
		RET(ENOEXEC);
	}
	el->elf_cls=ident[EI_CLASS];
	switch(el->elf_cls){
		case ELFCLASS32:eptr=&el->e32.ehdr,elen=sizeof(el->e32.ehdr);break;
		case ELFCLASS64:eptr=&el->e64.ehdr,elen=sizeof(el->e64.ehdr);break;
		default:
			log_verb("loading target class unknown: 0x%2x",el->elf_cls);
			RET(ENOEXEC);
	}
	CHKRET(file_pread(ld->file,0,eptr,elen));
	if(unlikely(ident[EI_DATA]!=ELFDATA2LSB)){
		log_verb("loading target is not little endian: 0x%2x",ident[EI_DATA]);
		RET(ENOEXEC);
	}
	if(unlikely(ident[EI_VERSION]!=EV_CURRENT)){
		log_verb("loading target version mismatch: 0x%2x",ident[EI_VERSION]);
		RET(ENOEXEC);
	}
	return 0;
}

int elf_loader_probe(file*f){
	char mag[SELFMAG];
	size_t size;
	if(unlikely(!f))RET(EINVAL);
	CHKRET(file_get_size(f,&size));
	if(size<sizeof(mag))RET(ENOEXEC);
	CHKRET(file_pread(f,0,mag,sizeof(mag)));
	if(memcmp(mag,ELFMAG,sizeof(mag))!=0)RET(ENOEXEC);
	return 0;
}
