/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ELF program loader
 *
 * Loads a native static ELF executable into a user address space: each PT_LOAD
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

#if __SIZEOF_POINTER__==4
typedef Elf32_Ehdr elf_ehdr;
typedef Elf32_Phdr elf_phdr;
#define ELF_NATIVE_CLASS ELFCLASS32
#define ELF_NATIVE_MACHINE EM_ARM
#define ELF_NATIVE_BITS 32
#define ELF_NATIVE_MACHINE_NAME "arm"
#elif __SIZEOF_POINTER__==8
typedef Elf64_Ehdr elf_ehdr;
typedef Elf64_Phdr elf_phdr;
#define ELF_NATIVE_CLASS ELFCLASS64
#define ELF_NATIVE_MACHINE EM_AARCH64
#define ELF_NATIVE_BITS 64
#define ELF_NATIVE_MACHINE_NAME "aarch64"
#else
#error unsupported native ELF word size
#endif

// PF_* from the program header into region protection
static uint32_t phdr_prot(uint32_t flags){
	uint32_t prot=0;
	if(has_bit(flags,PF_R))prot|=VM_READ;
	if(has_bit(flags,PF_W))prot|=VM_WRITE;
	if(has_bit(flags,PF_X))prot|=VM_EXEC;
	return prot;
}

static bool file_range_valid(uint64_t off,uint64_t len,size_t file_size){
	uint64_t size=file_size;
	return off<=size&&len<=size-off;
}

static int check_header(const elf_ehdr*eh){
	if(unlikely(memcmp(eh->e_ident,ELFMAG,SELFMAG)!=0)){
		log_warn("not an ELF image");
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_ident[EI_CLASS]!=ELF_NATIVE_CLASS)){
		log_warn("not a %u bit ELF image",ELF_NATIVE_BITS);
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
	if(unlikely(eh->e_version!=EV_CURRENT)){
		log_warn("unknown ELF header version %u",eh->e_version);
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_machine!=ELF_NATIVE_MACHINE)){
		log_warn("not an %s image, machine %u",ELF_NATIVE_MACHINE_NAME,eh->e_machine);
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
	if(unlikely(eh->e_ehsize!=sizeof(elf_ehdr))){
		log_warn("unexpected ELF header size %u",eh->e_ehsize);
		RET(ENOEXEC);
	}
	if(unlikely(eh->e_phentsize!=sizeof(elf_phdr))){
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
static int load_segment_data(file*f,mm_struct*mm,const elf_phdr*ph){
	int r;
	void*buff;
	size_t left=(size_t)ph->p_filesz,chunk,done=0;
	uint64_t offset=(uint64_t)ph->p_offset;
	if(left==0)return 0;
	if(unlikely(!(buff=mm_mem_alloc(PAGE_SIZE))))RET(ENOMEM);
	while(left>0){
		chunk=MIN(left,PAGE_SIZE);
		if(unlikely((r=file_pread(f,(off_t)(offset+done),buff,chunk))!=0))goto fail;
		r=mm_write_user(mm,(uintn_t)((uint64_t)ph->p_vaddr+done),buff,chunk);
		if(unlikely(r!=0))goto fail;
		done+=chunk,left-=chunk;
	}
	mm_mem_free(buff);
	return 0;
	fail:
	mm_mem_free(buff);
	RET(r);
}

static int load_segment(
	file*f,mm_struct*mm,const elf_phdr*ph,size_t file_size,uintn_t*brk
){
	int r;
	uintn_t start,end;
	uint32_t prot;
	uint64_t file_off=(uint64_t)ph->p_offset;
	uint64_t filesz=(uint64_t)ph->p_filesz;
	uint64_t vaddr=(uint64_t)ph->p_vaddr;
	uint64_t memsz=(uint64_t)ph->p_memsz;
	uint64_t vend;
	uint64_t user_start=(uint64_t)VIRT_USER_START;
	uint64_t image_limit=(uint64_t)VIRT_USER_STACK_TOP-
		VIRT_USER_STACK_SIZE-PAGE_SIZE;
	/*
	 * Validate the address before anything else, including before the
	 * empty-segment shortcut. The program break is derived from these
	 * addresses, and letting an unmapped segment past this check would let
	 * a crafted image put the break in kernel space or on top of the
	 * process's own stack.
	 */
	if(unlikely(filesz>memsz)){
		log_warn("segment filesz exceeds memsz");
		RET(ENOEXEC);
	}
	if(unlikely(
		file_off>(uint64_t)INT64_MAX||
		filesz>(uint64_t)INT64_MAX-file_off||
		!file_range_valid(file_off,filesz,file_size)
	)){
		log_warn("segment file range is outside the image");
		RET(ENOEXEC);
	}
	if(unlikely(vaddr<user_start)){
		log_warn("segment at 0x%"FMT_H64" is below the user area",vaddr);
		RET(ENOEXEC);
	}
	if(unlikely(vaddr>=image_limit||memsz>image_limit-vaddr)){
		log_warn("segment at 0x%"FMT_H64" runs into the signal or stack area",vaddr);
		RET(ENOEXEC);
	}
	// an empty segment is legal, but it neither maps memory nor sets brk
	if(unlikely(memsz==0))return 0;
	vend=vaddr+memsz;
	end=round_up((uintn_t)vend,PAGE_SIZE);
	if(brk&&end>*brk)*brk=end;
	start=round_down((uintn_t)vaddr,PAGE_SIZE);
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
		vaddr,vend,
		has_bit(prot,VM_READ)?'r':'-',
		has_bit(prot,VM_WRITE)?'w':'-',
		has_bit(prot,VM_EXEC)?'x':'-',
		filesz
	);
	// the pages are anonymous, so the bss tail past filesz is already zero
	return load_segment_data(f,mm,ph);
}

int elf_load(file*f,mm_struct*mm,uintn_t*entry){
	int r;
	uint16_t i;
	elf_ehdr eh;
	elf_phdr*ph=NULL;
	size_t file_size,phsize;
	uint64_t phoff,entry_addr,image_limit;
	uintn_t brk=0;
	bool entry_ok=false;
	if(unlikely(!f||!mm||!entry))RET(EINVAL);
	if(unlikely(f->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely((r=file_get_size(f,&file_size))!=0))RET(r);
	if(unlikely(file_size<sizeof(eh)))RET(ENOEXEC);
	if(unlikely((r=file_pread(f,0,&eh,sizeof(eh)))!=0))RET(r);
	if(unlikely((r=check_header(&eh))!=0))RET(r);
	phsize=(size_t)eh.e_phnum*sizeof(elf_phdr);
	phoff=(uint64_t)eh.e_phoff;
	if(unlikely(
		phoff>(uint64_t)INT64_MAX||
		phsize>(uint64_t)INT64_MAX-phoff||
		!file_range_valid(phoff,phsize,file_size)
	)){
		log_warn("program header table is outside the image");
		RET(ENOEXEC);
	}
	entry_addr=(uint64_t)eh.e_entry;
	image_limit=(uint64_t)VIRT_USER_STACK_TOP-
		VIRT_USER_STACK_SIZE-PAGE_SIZE;
	if(unlikely(
		(entry_addr&3)!=0||
		entry_addr<(uint64_t)VIRT_USER_START||entry_addr>=image_limit
	)){
		log_warn("entry point 0x%"FMT_H64" is outside the executable user area",entry_addr);
		RET(ENOEXEC);
	}
	if(unlikely(!(ph=mm_mem_alloc(phsize))))RET(ENOMEM);
	if(unlikely((r=file_pread(f,(off_t)phoff,ph,phsize))!=0))goto done;
	// reject an interpreter before mapping anything
	for(i=0;i<eh.e_phnum;i++)if(ph[i].p_type==PT_INTERP){
		log_warn("image needs an interpreter, only static binaries are supported");
		r=SETERR(ELIBBAD);
		goto done;
	}
	for(i=0;i<eh.e_phnum;i++){
		if(ph[i].p_type!=PT_LOAD)continue;
		// the break is updated inside, only for segments that validated
		if(unlikely((r=load_segment(f,mm,&ph[i],file_size,&brk))!=0))goto done;
		if(
			has_bit(ph[i].p_flags,PF_X)&&
			entry_addr>=(uint64_t)ph[i].p_vaddr&&
			entry_addr<(uint64_t)ph[i].p_vaddr+(uint64_t)ph[i].p_filesz
		)entry_ok=true;
	}
	if(unlikely(brk==0)){
		log_warn("no loadable segments");
		r=SETERR(ENOEXEC);
		goto done;
	}
	if(unlikely(!entry_ok)){
		log_warn("entry point is not in an executable file segment");
		r=SETERR(ENOEXEC);
		goto done;
	}
	mm->brk_start=mm->brk_end=brk;
	*entry=(uintn_t)entry_addr;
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
	 * Keep SP 16-byte aligned. This satisfies AAPCS64 and is stricter than
	 * the 8-byte public-interface alignment required by AAPCS32.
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
