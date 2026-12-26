/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ELF program loader
 *
 * Maps PT_LOAD segments as file-backed MAP_PRIVATE regions (demand-paged).
 * BSS past filesz is a separate anonymous mapping. ET_DYN images receive a
 * fixed load bias. When PT_INTERP is present the interpreter is mapped too
 * and *entry points at the interpreter; AT_ENTRY remains the main entry.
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
#include<elf-native.h>
#include<platform.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/mm/page.h>
#include<kernel/mm/fault.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task.h>
#include<kernel/task/perm.h>
#include<kernel/mm/vma.h>
#include<kernel/task/elf_load.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/time/timer.h>

#ifdef CONFIG_SELFTEST
static bool elf_test_random_failure;
void elf_test_fail_random(bool fail){elf_test_random_failure=fail;}
#endif

#if __SIZEOF_POINTER__==4
typedef Elf32_Ehdr elf_ehdr;
typedef Elf32_Phdr elf_phdr;
#define ELF_NATIVE_CLASS ELFCLASS32
#define ELF_NATIVE_BITS 32
#define ELF_MAIN_BIAS UL(0x00400000)
#define ELF_INTERP_BIAS UL(0x20000000)
#elif __SIZEOF_POINTER__==8
typedef Elf64_Ehdr elf_ehdr;
typedef Elf64_Phdr elf_phdr;
#define ELF_NATIVE_CLASS ELFCLASS64
#define ELF_NATIVE_BITS 64
#define ELF_MAIN_BIAS ULL(0x0000000000400000)
#define ELF_INTERP_BIAS ULL(0x0000000020000000)
#else
#error unsupported native ELF word size
#endif

#define ELF_INTERP_PATH_MAX 256

static uint32_t phdr_prot(uint32_t flags){
	uint32_t prot=0;
	if(has_bit(flags,PF_R))prot|=VM_READ;
	if(has_bit(flags,PF_W))prot|=VM_WRITE;
	if(has_bit(flags,PF_X))prot|=VM_EXEC;
	return prot;
}

#if defined(__x86_64__)
static uintn_t x86_elf_hwcap(void){
	uint32_t a,b,c,d;
	(void)a,(void)b,(void)c;
	x86_cpuid(1,0,&a,&b,&c,&d);
	return d;
}
#endif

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

static uint64_t image_user_limit(void){
	return (uint64_t)VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE-PAGE_SIZE;
}

static int elf_segment_bounds(
	const elf_phdr*ph,uint64_t bias,uintn_t*start,uintn_t*end
){
	uint64_t vaddr,limit=image_user_limit(),vend,map_end;
	if(!ph||!start||!end)return EINVAL;
	if((uint64_t)ph->p_vaddr>UINT64_MAX-bias)return ENOEXEC;
	vaddr=(uint64_t)ph->p_vaddr+bias;
	if(!ph->p_memsz){*start=*end=0;return 0;}
	if(vaddr<(uint64_t)VIRT_USER_START||vaddr>=limit||
		(uint64_t)ph->p_memsz>limit-vaddr)return ENOEXEC;
	vend=vaddr+(uint64_t)ph->p_memsz;
	*start=round_down((uintn_t)vaddr,PAGE_SIZE);
	map_end=round_up((uintn_t)vend,PAGE_SIZE);
	if(map_end<=*start||map_end>(uint64_t)VIRT_USER_END)return ENOEXEC;
	*end=(uintn_t)map_end;
	return 0;
}

static bool elf_range_free(mm_struct*mm,uintn_t start,uintn_t end){
	if(!mm||start>=end)return false;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->start>=end)break;
		if(area->end>start){
			spinlock_unlock(&mm->lock);
			return false;
		}
	}
	spinlock_unlock(&mm->lock);
	return true;
}

/*
 * Map one PT_LOAD at bias+p_vaddr. File bytes use a private file-backed VMA;
 * the BSS tail past filesz uses anonymous pages.
 */
static int load_segment(
	file*f,mm_struct*mm,const elf_phdr*ph,size_t file_size,
	uint64_t bias,uintn_t*brk
){
	int r;
	uint32_t prot;
	uint64_t file_off=(uint64_t)ph->p_offset;
	uint64_t filesz=(uint64_t)ph->p_filesz;
	uint64_t memsz=(uint64_t)ph->p_memsz;
	uint64_t vaddr=(uint64_t)ph->p_vaddr+bias;
	uint64_t vend,file_end;
	uint64_t map_start,map_file_end,map_mem_end,page_delta;
	uint64_t user_start=(uint64_t)VIRT_USER_START;
	uint64_t limit=image_user_limit();
	off_t map_off;

	if(unlikely(filesz>memsz)){
		log_warn("segment filesz exceeds memsz");
		RET(ENOEXEC);
	}
	if(unlikely((uint64_t)ph->p_vaddr>UINT64_MAX-bias))RET(ENOEXEC);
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
	if(unlikely(vaddr>=limit||memsz>limit-vaddr)){
		log_warn("segment at 0x%"FMT_H64" runs into the signal or stack area",vaddr);
		RET(ENOEXEC);
	}
	if(unlikely(memsz==0))return 0;

	vend=vaddr+memsz;
	file_end=vaddr+filesz;
	prot=phdr_prot(ph->p_flags);
	map_start=round_down((uintn_t)vaddr,PAGE_SIZE);
	map_mem_end=round_up((uintn_t)vend,PAGE_SIZE);
	if(brk&&map_mem_end>*brk)*brk=(uintn_t)map_mem_end;

	page_delta=vaddr-map_start;
	if(unlikely(file_off<page_delta)){
		log_warn("segment file offset is not congruent with vaddr");
		RET(ENOEXEC);
	}
	map_off=(off_t)(file_off-page_delta);
	if(unlikely((uint64_t)map_off%PAGE_SIZE!=0)){
		log_warn("aligned file offset is not page aligned");
		RET(ENOEXEC);
	}

	if(filesz>0){
		map_file_end=round_up((uintn_t)file_end,PAGE_SIZE);
		r=mm_map_area(
			mm,(uintn_t)map_start,(size_t)(map_file_end-map_start),
			prot,VM_PRIVATE,f,map_off
		);
		if(unlikely(r!=0))RET(r);
		/*
		 * The last file page may extend past p_filesz. ELF requires that
		 * remainder (and any BSS that shares the page) be zero, even when
		 * the file has more bytes after the segment.
		 */
		if(file_end<map_file_end&&has_bit(prot,VM_WRITE)){
			r=mm_zero_user(mm,(uintn_t)file_end,(size_t)(map_file_end-file_end));
			if(unlikely(r!=0))RET(r);
		}
	}else map_file_end=map_start;

	if(map_mem_end>map_file_end){
		r=mm_map_area(
			mm,(uintn_t)map_file_end,(size_t)(map_mem_end-map_file_end),
			prot,VM_PRIVATE|VM_ANON,NULL,0
		);
		if(unlikely(r!=0))RET(r);
	}

	log_verbose(
		"segment 0x%"FMT_H64"-0x%"FMT_H64" %c%c%c filesz %"FMT_U64" bias 0x%"FMT_H64,
		vaddr,vend,
		has_bit(prot,VM_READ)?'r':'-',
		has_bit(prot,VM_WRITE)?'w':'-',
		has_bit(prot,VM_EXEC)?'x':'-',
		filesz,bias
	);
	return 0;
}

static uintn_t find_at_phdr(const elf_phdr*ph,uint16_t phnum,uint64_t bias,uint64_t phoff){
	uint16_t i;
	for(i=0;i<phnum;i++){
		if(ph[i].p_type!=PT_LOAD)continue;
		if(phoff<(uint64_t)ph[i].p_offset)continue;
		if(phoff>=(uint64_t)ph[i].p_offset+(uint64_t)ph[i].p_filesz)continue;
		return (uintn_t)(bias+(uint64_t)ph[i].p_vaddr+(phoff-(uint64_t)ph[i].p_offset));
	}
	return (uintn_t)(bias+phoff);
}

static int read_phdrs(
	file*f,const elf_ehdr*eh,size_t file_size,elf_phdr**out_ph,size_t*out_phsize
){
	int r;
	elf_phdr*ph;
	size_t phsize=(size_t)eh->e_phnum*sizeof(elf_phdr);
	uint64_t phoff=(uint64_t)eh->e_phoff;
	if(unlikely(
		phoff>(uint64_t)INT64_MAX||
		phsize>(uint64_t)INT64_MAX-phoff||
		!file_range_valid(phoff,phsize,file_size)
	)){
		log_warn("program header table is outside the image");
		RET(ENOEXEC);
	}
	if(unlikely(!(ph=mm_mem_alloc(phsize))))RET(ENOMEM);
	if(unlikely((r=file_pread(f,(off_t)phoff,ph,phsize))!=0)){
		mm_mem_free(ph);
		RET(r);
	}
	*out_ph=ph;
	if(out_phsize)*out_phsize=phsize;
	return 0;
}

static int read_interp_path(file*f,const elf_phdr*iph,size_t file_size,char*path,size_t path_size){
	size_t n;
	if(unlikely(iph->p_filesz==0||iph->p_filesz>=path_size))RET(ENOEXEC);
	if(unlikely(!file_range_valid((uint64_t)iph->p_offset,(uint64_t)iph->p_filesz,file_size)))
		RET(ENOEXEC);
	n=(size_t)iph->p_filesz;
	if(unlikely(file_pread(f,(off_t)iph->p_offset,path,n)!=0))RET(EIO);
	path[n]=0;
	if(unlikely(path[0]!='/')){
		log_warn("interpreter path is not absolute");
		RET(ENOEXEC);
	}
	return 0;
}

int elf_load(file*f,mm_struct*mm,uintn_t*entry,elf_aux_info*aux){
	int r;
	elf_ehdr eh;
	elf_phdr*ph=NULL;
	file*interp=NULL;
	size_t file_size;
	uint16_t i,phnum=0;
	uint64_t main_bias=0,interp_bias=0;
	uintn_t main_entry=0,interp_entry=0,at_phdr=0,brk=0;
	uintn_t start_code=0,end_code=0,start_data=0,end_data=0;
	char interp_path[ELF_INTERP_PATH_MAX];
	const elf_phdr*iph=NULL;
	bool have_interp=false;

	if(unlikely(!f||!mm||!entry))RET(EINVAL);
	if(unlikely(f->type!=FILE_NORMAL))RET(EISDIR);
	if(unlikely((r=file_get_size(f,&file_size))!=0))RET(r);
	if(unlikely(file_size<sizeof(eh)))RET(ENOEXEC);
	if(unlikely((r=file_pread(f,0,&eh,sizeof(eh)))!=0))RET(r);
	if(unlikely((r=check_header(&eh))!=0))RET(r);
	if(unlikely((r=read_phdrs(f,&eh,file_size,&ph,NULL))!=0))RET(r);
	phnum=eh.e_phnum;

	for(i=0;i<phnum;i++)if(ph[i].p_type==PT_INTERP){
		iph=&ph[i];
		have_interp=true;
		break;
	}

	main_bias=(eh.e_type==ET_DYN)?ELF_MAIN_BIAS:0;
	main_entry=(uintn_t)((uint64_t)eh.e_entry+main_bias);

	{
		uintn_t local_brk=0;
		uint64_t segment_vaddr,segment_file_end;
		bool entry_ok=false;
		for(i=0;i<phnum;i++){
			if(ph[i].p_type!=PT_LOAD)continue;
			if(unlikely((r=load_segment(f,mm,&ph[i],file_size,main_bias,&local_brk))!=0))
				goto done;
			segment_vaddr=(uint64_t)ph[i].p_vaddr+main_bias;
			segment_file_end=segment_vaddr+(uint64_t)ph[i].p_filesz;
			if(ph[i].p_flags&PF_X){
				if(!start_code||segment_vaddr<start_code)start_code=segment_vaddr;
				if(segment_file_end>end_code)end_code=segment_file_end;
			}
			if(segment_vaddr>start_data)start_data=segment_vaddr;
			if(segment_file_end>end_data)end_data=segment_file_end;
			if(
				has_bit(ph[i].p_flags,PF_X)&&
				(uint64_t)main_entry>=(uint64_t)ph[i].p_vaddr+main_bias&&
				(uint64_t)main_entry<(uint64_t)ph[i].p_vaddr+main_bias+(uint64_t)ph[i].p_filesz
			)entry_ok=true;
		}
		if(unlikely(local_brk==0)){
			log_warn("no loadable segments");
			r=SETERR(ENOEXEC);
			goto done;
		}
		if(unlikely(!entry_ok)){
			log_warn("entry point is not in an executable file segment");
			r=SETERR(ENOEXEC);
			goto done;
		}
		brk=local_brk;
		at_phdr=find_at_phdr(ph,phnum,main_bias,(uint64_t)eh.e_phoff);
	}

	if(have_interp){
		elf_ehdr ieh;
		elf_phdr*iphdrs=NULL;
		size_t ifile_size;
		uint16_t j;
		bool ientry_ok=false;

		if(unlikely((r=read_interp_path(f,iph,file_size,interp_path,sizeof(interp_path)))!=0))
			goto done;
		if(unlikely((r=file_open_retry(NULL,&interp,interp_path,FILE_ROX))!=0)){
			log_warn("cannot open interpreter %s: %s",interp_path,strerror(r));
			goto done;
		}
		if(file_permission(interp,PERM_READ))mm->nondumpable=true;
		if(aux&&aux->trusted_interp&&(!interp->fs||!interp->fs->drv||strcmp(interp->fs->drv->name,"kifs"))){
			r=EPERM;
			goto done;
		}
		if(unlikely((r=file_get_size(interp,&ifile_size))!=0))goto done;
		if(unlikely((r=file_pread(interp,0,&ieh,sizeof(ieh)))!=0))goto done;
		if(unlikely((r=check_header(&ieh))!=0))goto done;
		if(unlikely((r=read_phdrs(interp,&ieh,ifile_size,&iphdrs,NULL))!=0))goto done;

		interp_bias=(ieh.e_type==ET_DYN)?ELF_INTERP_BIAS:0;
		interp_entry=(uintn_t)((uint64_t)ieh.e_entry+interp_bias);
		/* Check the complete interpreter footprint before mapping any of it.
		 * PT_LOAD segments in one image may legally share a page. */
		for(j=0;j<ieh.e_phnum;j++)if(iphdrs[j].p_type==PT_LOAD){
			uintn_t map_start,map_end;
			if(unlikely((r=elf_segment_bounds(
				&iphdrs[j],interp_bias,&map_start,&map_end))!=0)){
				mm_mem_free(iphdrs);
				goto done;
			}
			if(map_start!=map_end&&!elf_range_free(mm,map_start,map_end)){
				log_warn("interpreter segment overlaps the main image");
				r=ENOEXEC;
				mm_mem_free(iphdrs);
				goto done;
			}
		}
		for(j=0;j<ieh.e_phnum;j++){
			if(iphdrs[j].p_type==PT_INTERP){
				log_warn("interpreter itself needs an interpreter");
				r=SETERR(ELIBBAD);
				mm_mem_free(iphdrs);
				goto done;
			}
			if(iphdrs[j].p_type!=PT_LOAD)continue;
			if(unlikely((r=load_segment(
				interp,mm,&iphdrs[j],ifile_size,interp_bias,NULL
			))!=0)){
				mm_mem_free(iphdrs);
				goto done;
			}
			if(
				has_bit(iphdrs[j].p_flags,PF_X)&&
				(uint64_t)interp_entry>=(uint64_t)iphdrs[j].p_vaddr+interp_bias&&
				(uint64_t)interp_entry<(uint64_t)iphdrs[j].p_vaddr+interp_bias+
					(uint64_t)iphdrs[j].p_filesz
			)ientry_ok=true;
		}
		mm_mem_free(iphdrs);
		if(unlikely(!ientry_ok)){
			log_warn("interpreter entry is not in an executable segment");
			r=SETERR(ENOEXEC);
			goto done;
		}
		*entry=interp_entry;
	}else *entry=main_entry;

	mm->start_code=start_code;
	mm->end_code=end_code;
	mm->start_data=start_data;
	mm->end_data=end_data;
	mm_vma_refresh_exec_stats(mm);
	mm->brk_start=mm->brk_end=brk;
	if(aux){
		aux->at_phdr=at_phdr;
		aux->at_phent=sizeof(elf_phdr);
		aux->at_phnum=phnum;
		aux->at_entry=main_entry;
		aux->at_base=have_interp?interp_bias:0;
		/* execfn filled by elf_load_path */
		if(!aux->execfn)aux->execfn="";
	}
	log_verbose(
		"entry 0x%"FMT_HN" main 0x%"FMT_HN" base 0x%"FMT_HN" brk 0x%"FMT_HN,
		*entry,main_entry,have_interp?(uintn_t)interp_bias:0,brk
	);
	r=0;
done:
	if(interp)file_unref(interp);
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
	*sp=top;
	return 0;
}

int elf_setup_stack_args(
	mm_struct*mm,uintn_t*sp,char*const argv[],char*const envp[],
	const elf_aux_info*aux
){
	int r;
	size_t argc=0,envc=0,i,words,aux_words=0;
	uintn_t top,at,*vec=NULL,*av=NULL,*ev=NULL,random_addr=0,platform_addr=0;
	uintn_t execfn_addr=0;
	const char*execfn;

	if(unlikely(!mm||!sp))RET(EINVAL);
	if(unlikely((r=elf_setup_stack(mm,&top))!=0))RET(r);
	if(argv)while(argv[argc]){
		if(unlikely(argc>=EXEC_ARG_BYTES_MAX/sizeof(*av)))RET(E2BIG);
		argc++;
	}
	if(envp)while(envp[envc]){
		if(unlikely(envc>=EXEC_ARG_BYTES_MAX/sizeof(*ev)))RET(E2BIG);
		envc++;
	}

	if(unlikely(!(av=kvzalloc((argc+1)*sizeof(*av)))))RET(ENOMEM);
	if(unlikely(!(ev=kvzalloc((envc+1)*sizeof(*ev))))){
		kvfree(av);
		RET(ENOMEM);
	}
	at=top;
	execfn=aux&&aux->execfn?aux->execfn:"";
	{
		size_t len=strlen(execfn)+1;
		if(unlikely(len>32768||at-len<top-VIRT_USER_STACK_SIZE)){
			r=SETERR(E2BIG);goto done;
		}
		at-=len,execfn_addr=at;
		if(unlikely((r=mm_write_user(mm,at,execfn,len))!=0))goto done;
	}
	if(aux){
		/* AT_RANDOM backs the stack canary of static libc programs; without
		 * it glibc dereferences a null pointer before main(). AT_PLATFORM
		 * and AT_CLKTCK are part of the same Linux startup contract. */
		static const char platform_name[]=ELF_NATIVE_MACHINE_NAME;
		uint8_t random[16];
		size_t len=sizeof(platform_name);
		if(
#ifdef CONFIG_SELFTEST
			elf_test_random_failure||
#endif
			hwrng_read_random(random,sizeof(random),true)!=0
		){
			r=SETERR(EIO);
			goto done;
		}
		at=(at-sizeof(random))&~(uintn_t)15;
		if(unlikely(at<top-VIRT_USER_STACK_SIZE)){r=SETERR(E2BIG);goto done;}
		random_addr=at;
		if(unlikely((r=mm_write_user(mm,at,random,sizeof(random)))!=0))goto done;
		if(unlikely(len>32768||at-len<top-VIRT_USER_STACK_SIZE)){
			r=SETERR(E2BIG);goto done;
		}
		at-=len,platform_addr=at;
		if(unlikely((r=mm_write_user(mm,at,platform_name,len))!=0))goto done;
	}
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
	mm->arg_start=argc?av[0]:0;
	mm->arg_end=argc?av[argc-1]+strlen(argv[argc-1])+1:0;
	mm->env_start=envc?ev[0]:0;
	mm->env_end=envc?ev[envc-1]+strlen(envp[envc-1])+1:0;

	/* argc + argv + NULL + envp + NULL + auxv pairs ending with AT_NULL */
	aux_words=aux?40:2; /* up to 19 key/value pairs + AT_NULL = 40 words */
	words=1+(argc+1)+(envc+1)+aux_words;
	if(unlikely(!(vec=kvzalloc(words*sizeof(*vec))))){
		r=SETERR(ENOMEM);goto done;
	}
	vec[0]=argc;
	for(i=0;i<argc;i++)vec[1+i]=av[i];
	for(i=0;i<envc;i++)vec[1+argc+1+i]=ev[i];
	{
		size_t o=1+(argc+1)+(envc+1);
		if(aux){
			vec[o++]=AT_PHDR;vec[o++]=aux->at_phdr;
			vec[o++]=AT_PHENT;vec[o++]=aux->at_phent;
			vec[o++]=AT_PHNUM;vec[o++]=aux->at_phnum;
			vec[o++]=AT_PAGESZ;vec[o++]=PAGE_SIZE;
			vec[o++]=AT_BASE;vec[o++]=aux->at_base;
			vec[o++]=AT_ENTRY;vec[o++]=aux->at_entry;
			vec[o++]=AT_EXECFN;vec[o++]=execfn_addr;
			vec[o++]=AT_UID;vec[o++]=aux->uid;
			vec[o++]=AT_EUID;vec[o++]=aux->euid;
			vec[o++]=AT_GID;vec[o++]=aux->gid;
			vec[o++]=AT_EGID;vec[o++]=aux->egid;
			vec[o++]=AT_SECURE;vec[o++]=aux->secure;
			vec[o++]=AT_RANDOM;vec[o++]=random_addr;
			vec[o++]=AT_PLATFORM;vec[o++]=platform_addr;
			vec[o++]=AT_CLKTCK;vec[o++]=100;
			vec[o++]=AT_MINSIGSTKSZ;vec[o++]=aux->at_minsigstksz;
			#if defined(__aarch64__)
			vec[o++]=AT_HWCAP;vec[o++]=arm_hwcap();
			vec[o++]=AT_HWCAP2;vec[o++]=arm_hwcap2();
			#elif defined(__x86_64__)
			vec[o++]=AT_HWCAP;vec[o++]=x86_elf_hwcap();
			/* Keep the Linux extension key present for x86 startup. */
			vec[o++]=AT_HWCAP2;vec[o++]=0;
			#endif
		}
		vec[o++]=AT_NULL;vec[o++]=0;
	}
	at=round_down(at-words*sizeof(*vec),16);
	if(unlikely(at<top-VIRT_USER_STACK_SIZE)){
		r=SETERR(E2BIG);goto done;
	}
	r=mm_write_user(mm,at,vec,words*sizeof(*vec));
	if(r==0){
		*sp=at;
		mm->start_stack=at;
	}
done:
	kvfree(vec),kvfree(av),kvfree(ev);
	if(unlikely(r!=0))RET(r);
	return 0;
}

int elf_load_path(const char*path,mm_struct*mm,uintn_t*entry,elf_aux_info*aux){
	int r;
	file*f=NULL;
	elf_aux_info local={0};
	elf_aux_info*use=aux?aux:&local;
	if(unlikely(!path||!mm||!entry))RET(EINVAL);
	use->execfn=path;
	if(unlikely((r=file_open_retry(NULL,&f,path,FILE_ROX))!=0))RET(r);
	r=elf_load(f,mm,entry,use);
	file_unref(f);
	if(unlikely(r!=0))RET(r);
	return 0;
}
