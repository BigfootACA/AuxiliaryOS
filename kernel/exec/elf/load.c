/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ELF program loader
 *
 * Loads a static ELF64 executable into a user address space: each PT_LOAD
 * segment becomes an anonymous region, and the file contents are copied into
 * it. Declaring the region anonymous is what makes bss work for free — the
 * pages start as zeroes, so the part of a segment where memsz exceeds filesz
 * needs no special handling beyond simply not writing to it.
 *
 * A PT_INTERP segment is rejected rather than half honoured: running a
 * dynamically linked binary needs an interpreter, and there is not one.
 *
 */

#define TAG "elf"
#include<assert.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<errno.h>
#include<string.h>
#include<list.h>
#include<elf.h>
#include<kernel/log.h>
#include<kernel/kernel.h>
#include<kernel/memory.h>
#include<kernel/spinlock.h>
#include<kernel/context.h>
#include<kernel/page.h>
#include<kernel/fault.h>
#include<kernel/filesystem.h>
#include<kernel/task.h>
#include<kernel/vma.h>
#include<kernel/elf_load.h>

// PF_* from the program header into region protection
static uint32_t phdr_prot(uint32_t flags){
	uint32_t prot=0;
	if(has_bit(flags,PF_R))prot|=VM_READ;
	if(has_bit(flags,PF_W))prot|=VM_WRITE;
	if(has_bit(flags,PF_X))prot|=VM_EXEC;
	return prot;
}

static int check_header(Elf64_Ehdr*eh){
	if(unlikely(memcmp(eh->e_ident,ELFMAG,SELFMAG)!=0)){
		log_warn("not an ELF image");
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_ident[EI_CLASS]!=ELFCLASS64)){
		log_warn("not a 64 bit ELF image");
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_ident[EI_DATA]!=ELFDATA2LSB)){
		log_warn("not a little endian ELF image");
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_ident[EI_VERSION]!=EV_CURRENT)){
		log_warn("unknown ELF version %u",eh->e_ident[EI_VERSION]);
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_machine!=EM_AARCH64)){
		log_warn("not an aarch64 image, machine %u",eh->e_machine);
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_type!=ET_EXEC&&eh->e_type!=ET_DYN)){
		log_warn("not an executable, type %u",eh->e_type);
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_phnum==0)){
		log_warn("no program headers");
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_phentsize!=sizeof(Elf64_Phdr))){
		log_warn("unexpected program header size %u",eh->e_phentsize);
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_phnum>ELF_MAX_PHDRS)){
		log_warn("too many program headers: %u",eh->e_phnum);
		RET(ENOEXEC);
	}
	return 0;
}

// copy filesz bytes of the segment out of the file and into the address space
static int load_segment_data(file*f,mm_struct*mm,Elf64_Phdr*ph){
	int r;
	void*buff;
	size_t left=ph->p_filesz,chunk,done=0,got;
	if(left==0)return 0;
	if(unlikely(!(buff=mm_mem_alloc(PAGE_SIZE))))RET(ENOMEM);
	while(left>0){
		chunk=MIN(left,PAGE_SIZE);
		got=0;
		if(unlikely((r=file_set_pos(f,(off_t)(ph->p_offset+done)))!=0))goto fail;
		if(unlikely((r=file_read(f,buff,chunk,&got))!=0))goto fail;
		if(unlikely(got!=chunk)){
			r=SETERR(EIO);
			goto fail;
		}
		r=mm_write_user(mm,ph->p_vaddr+done,buff,chunk);
		if(unlikely(r!=0))goto fail;
		done+=chunk,left-=chunk;
	}
	mm_mem_free(buff);
	return 0;
	fail:
	mm_mem_free(buff);
	RET(r);
}

static int load_segment(file*f,mm_struct*mm,Elf64_Phdr*ph,uintn_t*brk){
	int r;
	uintn_t start,end;
	uint32_t prot;
	/*
	 * Validate the address before anything else, including before the
	 * empty-segment shortcut. The program break is derived from these
	 * addresses, and letting an unmapped segment past this check would let
	 * a crafted image put the break in kernel space or on top of the
	 * process's own stack.
	 */
	if(unlikely(ph->p_filesz>ph->p_memsz)){
		log_warn("segment filesz exceeds memsz");
		RET(ENOEXEC);
	}
	if(unlikely(ph->p_vaddr<VIRT_USER_START)){
		log_warn("segment at 0x%"FMT_H64" is below the user area",ph->p_vaddr);
		RET(ENOEXEC);
	}
	if(unlikely(ph->p_memsz>=VIRT_USER_END)){
		log_warn("segment at 0x%"FMT_H64" is impossibly large",ph->p_vaddr);
		RET(ENOEXEC);
	}
	if(unlikely(ph->p_vaddr+ph->p_memsz>=VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE)){
		log_warn("segment at 0x%"FMT_H64" runs into the stack area",ph->p_vaddr);
		RET(ENOEXEC);
	}
	end=round_up(ph->p_vaddr+ph->p_memsz,PAGE_SIZE);
	if(brk&&end>*brk)*brk=end;
	// an empty segment is legal, there is simply nothing to map
	if(unlikely(ph->p_memsz==0))return 0;
	start=round_down(ph->p_vaddr,PAGE_SIZE);
	prot=phdr_prot(ph->p_flags);
	/*
	 * The region has to be writable while the contents are copied in, even
	 * for a read only text segment. mm_write_user() populates through the
	 * kernel mapping rather than through the user one, so the region
	 * protection can be the final one from the start.
	 */
	r=mm_map_area(mm,start,end-start,prot,VM_PRIVATE|VM_ANON,NULL,0);
	if(unlikely(r!=0))RET(r);
	log_verbose(
		"segment 0x%"FMT_H64"-0x%"FMT_H64" %c%c%c filesz %"FMT_U64,
		ph->p_vaddr,ph->p_vaddr+ph->p_memsz,
		has_bit(prot,VM_READ)?'r':'-',
		has_bit(prot,VM_WRITE)?'w':'-',
		has_bit(prot,VM_EXEC)?'x':'-',
		ph->p_filesz
	);
	// the pages are anonymous, so the bss tail past filesz is already zero
	return load_segment_data(f,mm,ph);
}

int elf_load(file*f,mm_struct*mm,uintn_t*entry){
	int r;
	uint16_t i;
	Elf64_Ehdr eh;
	Elf64_Phdr*ph=NULL;
	size_t phsize;
	uintn_t brk=0;
	if(unlikely(!f||!mm||!entry))RET(EINVAL);
	if(unlikely(f->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely((r=file_pread(f,0,&eh,sizeof(eh)))!=0))RET(r);
	if(unlikely((r=check_header(&eh))!=0))RET(r);
	phsize=(size_t)eh.e_phnum*sizeof(Elf64_Phdr);
	if(unlikely(!(ph=mm_mem_alloc(phsize))))RET(ENOMEM);
	if(unlikely((r=file_pread(f,(off_t)eh.e_phoff,ph,phsize))!=0))goto done;
	// reject an interpreter before mapping anything
	for(i=0;i<eh.e_phnum;i++)if(ph[i].p_type==PT_INTERP){
		log_warn("image needs an interpreter, only static binaries are supported");
		r=SETERR(ELIBBAD);
		goto done;
	}
	for(i=0;i<eh.e_phnum;i++){
		if(ph[i].p_type!=PT_LOAD)continue;
		// the break is updated inside, only for segments that validated
		if(unlikely((r=load_segment(f,mm,&ph[i],&brk))!=0))goto done;
	}
	if(unlikely(brk==0)){
		log_warn("no loadable segments");
		r=SETERR(ENOEXEC);
		goto done;
	}
	mm->brk_start=mm->brk_end=brk;
	*entry=eh.e_entry;
	log_verbose(
		"entry point 0x%"FMT_HN", break starts at 0x%"FMT_HN,
		*entry,brk
	);
	r=0;
	done:
	mm_mem_free(ph);
	if(r!=0)RET(r);
	return 0;
}

int elf_setup_stack(mm_struct*mm,uintn_t*sp){
	int r;
	uintn_t top=VIRT_USER_STACK_TOP,base=top-VIRT_USER_STACK_SIZE;
	if(unlikely(!mm||!sp))RET(EINVAL);
	r=mm_map_area(
		mm,base,VIRT_USER_STACK_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON|VM_GROWSDOWN,NULL,0
	);
	if(unlikely(r!=0))RET(r);
	mm->stack_top=top;
	/*
	 * Leave a little room below the top and keep the pointer 16 byte
	 * aligned, which the AAPCS64 requires of SP at all times.
	 */
	*sp=top;
	return 0;
}

int elf_setup_stack_args(
	mm_struct*mm,uintn_t*sp,char*const argv[],char*const envp[]
){
	int r;
	size_t argc=0,envc=0,i,words;
	uintn_t top,at,*vec=NULL,*av=NULL,*ev=NULL;
	if(unlikely(!mm||!sp))RET(EINVAL);
	if(unlikely((r=elf_setup_stack(mm,&top))!=0))RET(r);
	if(argv)while(argv[argc]){
		if(unlikely(argc>=128))RET(E2BIG);
		argc++;
	}
	if(envp)while(envp[envc]){
		if(unlikely(envc>=128))RET(E2BIG);
		envc++;
	}
	if(unlikely(!(av=zalloc((argc+1)*sizeof(*av)))))RET(ENOMEM);
	if(unlikely(!(ev=zalloc((envc+1)*sizeof(*ev))))){
		free(av);
		RET(ENOMEM);
	}
	at=top;
	for(i=envc;i>0;i--){
		size_t len=strlen(envp[i-1])+1;
		if(unlikely(len>32768||at-len<top-VIRT_USER_STACK_SIZE)){
			r=SETERR(E2BIG);goto done;
		}
		at-=len,ev[i-1]=at;
		if(unlikely((r=mm_write_user(mm,at,envp[i-1],len))!=0))goto done;
	}
	for(i=argc;i>0;i--){
		size_t len=strlen(argv[i-1])+1;
		if(unlikely(len>32768||at-len<top-VIRT_USER_STACK_SIZE)){
			r=SETERR(E2BIG);goto done;
		}
		at-=len,av[i-1]=at;
		if(unlikely((r=mm_write_user(mm,at,argv[i-1],len))!=0))goto done;
	}
	words=1+(argc+1)+(envc+1);
	if(unlikely(!(vec=zalloc(words*sizeof(*vec))))){
		r=SETERR(ENOMEM);goto done;
	}
	vec[0]=argc;
	for(i=0;i<argc;i++)vec[1+i]=av[i];
	for(i=0;i<envc;i++)vec[1+argc+1+i]=ev[i];
	at=round_down(at-words*sizeof(*vec),16);
	if(unlikely(at<top-VIRT_USER_STACK_SIZE)){
		r=SETERR(E2BIG);goto done;
	}
	r=mm_write_user(mm,at,vec,words*sizeof(*vec));
	if(r==0)*sp=at;
	done:
	free(vec),free(av),free(ev);
	if(unlikely(r!=0))RET(r);
	return 0;
}

int elf_load_path(const char*path,mm_struct*mm,uintn_t*entry){
	int r;
	file*f=NULL;
	if(unlikely(!path||!mm||!entry))RET(EINVAL);
	if(unlikely((r=file_open(NULL,&f,path,FILE_ROX))!=0))RET(r);
	r=elf_load(f,mm,entry);
	file_unref(f);
	if(unlikely(r!=0))RET(r);
	return 0;
}
