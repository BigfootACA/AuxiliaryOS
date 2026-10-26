/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"
#include<sys/mman.h>
#include<fcntl.h>

#define LDSO_PHDR_MAX 64

#if __SIZEOF_POINTER__==8
#define LDSO_EH_CLASS ELFCLASS64
#define LDSO_EH_MACHINE EM_AARCH64
#else
#define LDSO_EH_CLASS ELFCLASS32
#define LDSO_EH_MACHINE EM_ARM
#endif

int ldso_check_eh(const Elf_Ehdr*eh){
	if(eh->e_ident[0]!=ELFMAG0||eh->e_ident[1]!=ELFMAG1||
		eh->e_ident[2]!=ELFMAG2||eh->e_ident[3]!=ELFMAG3)return -1;
	if(eh->e_ident[EI_CLASS]!=LDSO_EH_CLASS||
		eh->e_ident[EI_DATA]!=ELFDATA2LSB||
		eh->e_ident[EI_VERSION]!=EV_CURRENT)return -1;
	if(eh->e_type!=ET_DYN&&eh->e_type!=ET_EXEC)return -1;
	if(eh->e_machine!=LDSO_EH_MACHINE||eh->e_version!=EV_CURRENT)return -1;
	if(eh->e_ehsize!=sizeof(Elf_Ehdr))return -1;
	if(eh->e_phentsize!=sizeof(Elf_Phdr))return -1;
	return 0;
}

static int ldso_open(const char*path){
	return (int)ldso_syscall(
		SYS_openat,(intn_t)AT_FDCWD,(intn_t)(uintptr_t)path,
		O_RDONLY|O_CLOEXEC,0,0,0
	);
}

static void ldso_close(int fd){
	(void)ldso_syscall(SYS_close,fd,0,0,0,0,0);
}

static intn_t ldso_pread(int fd,void*buf,size_t len,uint64_t off){
	if(ldso_syscall(SYS_lseek,fd,(intn_t)off,0,0,0,0)<0)return -1;
	return ldso_syscall(SYS_read,fd,(intn_t)(uintptr_t)buf,(intn_t)len,0,0,0);
}

static intn_t ldso_file_size(int fd){
	return ldso_syscall(SYS_lseek,fd,0,SEEK_END,0,0,0);
}

static void*ldso_mmap(
	void*addr,size_t len,int prot,int flags,int fd,uint64_t off
){
	intn_t r=ldso_syscall(
		SYS_mmap,(intn_t)(uintptr_t)addr,(intn_t)len,prot,flags,fd,(intn_t)off
	);
	if(r<0)return MAP_FAILED;
	return (void*)(uintptr_t)r;
}

static int ldso_munmap(void*addr,size_t len){
	return (int)ldso_syscall(
		SYS_munmap,(intn_t)(uintptr_t)addr,(intn_t)len,0,0,0,0
	);
}

static uintn_t page_down(uintn_t v){return v&~(uintn_t)(PAGE_SIZE-1);}
static uintn_t page_up(uintn_t v){return (v+PAGE_SIZE-1)&~(uintn_t)(PAGE_SIZE-1);}

static int range_in_segments(
	const Elf_Phdr*ph,size_t count,uintn_t address,uintn_t size
){
	for(size_t i=0;i<count;i++){
		uintn_t start,end;
		if(ph[i].p_type!=PT_LOAD)continue;
		start=(uintn_t)ph[i].p_vaddr;
		end=start+(uintn_t)ph[i].p_memsz;
		if(address<start||address>end)continue;
		if(size<=end-address)return 1;
	}
	return 0;
}

static int phdr_in_segments(
	const Elf_Phdr*ph,size_t count,uint64_t offset,size_t size,
	uintn_t*address
){
	for(size_t i=0;i<count;i++){
		uintn_t delta;
		if(ph[i].p_type!=PT_LOAD||offset<ph[i].p_offset)continue;
		delta=(uintn_t)(offset-ph[i].p_offset);
		if(delta>ph[i].p_filesz||size>ph[i].p_filesz-delta)continue;
		if(!range_in_segments(ph,count,(uintn_t)ph[i].p_vaddr+delta,size))
			continue;
		*address=(uintn_t)ph[i].p_vaddr+delta;
		return 1;
	}
	return 0;
}

static int prot_of(uint32_t pflags){
	int prot=0;
	if(pflags&PF_R)prot|=PROT_READ;
	if(pflags&PF_W)prot|=PROT_WRITE;
	if(pflags&PF_X)prot|=PROT_EXEC;
	return prot;
}

int ldso_file_exists(const char*path){
	int fd=ldso_open(path);
	if(fd<0)return 0;
	ldso_close(fd);
	return 1;
}

static void unload_failed(ldso_module*mod){
	if(mod->map_base&&mod->map_size)
		(void)ldso_munmap((void*)(uintptr_t)mod->map_base,mod->map_size);
	mod->map_base=0;
	mod->map_size=0;
}

static int zero_file_tail(uintn_t start,uintn_t end,int prot){
	if(!(prot&PROT_WRITE))return 0;
	ldso_memset((void*)(uintptr_t)start,0,end-start);
	return 0;
}

int ldso_load_path(const char*path,ldso_module*mod){
	int fd=-1;
	Elf_Ehdr eh;
	Elf_Phdr ph[LDSO_PHDR_MAX];
	size_t i,ph_bytes;
	intn_t file_size;
	uintn_t min_v=~(uintn_t)0,max_v=0,span,bias,ph_address=0;
	void*reserve;

	ldso_memset(mod,0,sizeof(*mod));
	mod->used=true;
	ldso_strlcpy(mod->name_buf,path,sizeof(mod->name_buf));
	mod->name=mod->name_buf;
	mod->soname=mod->soname_buf;
	fd=ldso_open(path);
	if(fd<0){
		ldso_error_set(LDSO_ERR_OPEN,"cannot open ",path,NULL);
		return -1;
	}
	file_size=ldso_file_size(fd);
	if(file_size<0){
		ldso_error_set(LDSO_ERR_FORMAT,"cannot determine file size: ",path,NULL);
		goto fail;
	}
	if(file_size<(intn_t)sizeof(eh)){
		ldso_error_set(LDSO_ERR_FORMAT,"truncated ELF header: ",path,NULL);
		goto fail;
	}
	if(ldso_pread(fd,&eh,sizeof(eh),0)!=(intn_t)sizeof(eh)||ldso_check_eh(&eh)!=0){
		ldso_error_set(LDSO_ERR_FORMAT,"not an ELF shared object: ",path,NULL);
		goto fail;
	}
	if(eh.e_phnum==0||eh.e_phnum>LDSO_PHDR_MAX){
		ldso_error_set(LDSO_ERR_FORMAT,"invalid program header count: ",path,NULL);
		goto fail;
	}
	ph_bytes=eh.e_phnum*sizeof(Elf_Phdr);
	if(eh.e_phoff>(uint64_t)file_size||
		ph_bytes>(uint64_t)file_size-eh.e_phoff){
		ldso_error_set(LDSO_ERR_FORMAT,"program headers exceed file: ",path,NULL);
		goto fail;
	}
	if(eh.e_shoff){
		size_t sh_bytes=sizeof(Elf_Shdr);
		if(eh.e_shentsize!=sh_bytes||eh.e_shoff>(uint64_t)file_size||
			sh_bytes>(uint64_t)file_size-eh.e_shoff||
			(eh.e_shnum&&(uint64_t)eh.e_shnum>
			((uint64_t)file_size-eh.e_shoff)/sh_bytes)){
			ldso_error_set(LDSO_ERR_FORMAT,"section headers exceed file: ",path,NULL);
			goto fail;
		}
	}
	if(ldso_pread(fd,ph,ph_bytes,eh.e_phoff)!=(intn_t)ph_bytes){
		ldso_error_set(LDSO_ERR_FORMAT,"cannot read program headers: ",path,NULL);
		goto fail;
	}
	for(i=0;i<eh.e_phnum;i++){
		uintn_t start,end,align;
		if(ph[i].p_type==PT_TLS){
			ldso_error_set(
				LDSO_ERR_TLS,"thread-local storage is not supported: ",path,NULL
			);
			goto fail;
		}
		if(ph[i].p_type!=PT_LOAD&&ph[i].p_type!=PT_DYNAMIC)continue;
		if(ph[i].p_filesz>ph[i].p_memsz||
			((ph[i].p_flags&PF_W)&&(ph[i].p_flags&PF_X))){
			ldso_error_set(LDSO_ERR_FORMAT,"invalid load segment: ",path,NULL);
			goto fail;
		}
		if(ph[i].p_offset>(uint64_t)file_size||
			ph[i].p_filesz>(uint64_t)file_size-ph[i].p_offset){
			ldso_error_set(LDSO_ERR_FORMAT,"segment exceeds file: ",path,NULL);
			goto fail;
		}
		align=(uintn_t)ph[i].p_align;
		if(align>1&&((align&(align-1))||
			(((uintn_t)ph[i].p_vaddr&(align-1))!=
			((uintn_t)ph[i].p_offset&(align-1))))){
			ldso_error_set(LDSO_ERR_FORMAT,"invalid segment alignment: ",path,NULL);
			goto fail;
		}
		start=(uintn_t)ph[i].p_vaddr;
		if(ph[i].p_memsz>~(uintn_t)0-start){
			ldso_error_set(LDSO_ERR_FORMAT,"segment address overflow: ",path,NULL);
			goto fail;
		}
		end=start+(uintn_t)ph[i].p_memsz;
		if(ph[i].p_type==PT_LOAD&&ph[i].p_filesz&&
			((start&(PAGE_SIZE-1))!=((uintn_t)ph[i].p_offset&(PAGE_SIZE-1)))){
			ldso_error_set(LDSO_ERR_FORMAT,"unsupported segment alignment: ",path,NULL);
			goto fail;
		}
		if(ph[i].p_type!=PT_LOAD)continue;
		if(mod->segment_count>=LDSO_MAX_SEGMENTS){
			ldso_error_set(LDSO_ERR_FORMAT,"too many load segments: ",path,NULL);
			goto fail;
		}
		mod->segments[mod->segment_count].vaddr=start;
		mod->segments[mod->segment_count].memsz=(uintn_t)ph[i].p_memsz;
		mod->segments[mod->segment_count].offset=ph[i].p_offset;
		mod->segments[mod->segment_count].filesz=ph[i].p_filesz;
		mod->segments[mod->segment_count].flags=ph[i].p_flags;
		mod->segment_count++;
		if(start<min_v)min_v=start;
		if(end>max_v)max_v=end;
	}
	if(max_v<=min_v){
		ldso_error_set(LDSO_ERR_FORMAT,"no loadable segment: ",path,NULL);
		goto fail;
	}
	min_v=page_down(min_v);
	if(max_v>~(uintn_t)0-(PAGE_SIZE-1)){
		ldso_error_set(LDSO_ERR_FORMAT,"mapping size overflow: ",path,NULL);
		goto fail;
	}
	max_v=page_up(max_v);
	span=max_v-min_v;
	reserve=ldso_mmap(NULL,span,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(reserve==MAP_FAILED){
		ldso_error_set(LDSO_ERR_MEMORY,"cannot reserve address space: ",path,NULL);
		goto fail;
	}
	bias=(uintn_t)(uintptr_t)reserve-min_v;
	mod->base=bias;
	mod->map_base=(uintn_t)(uintptr_t)reserve;
	mod->map_size=span;
	mod->phnum=eh.e_phnum;
	if(phdr_in_segments(ph,eh.e_phnum,eh.e_phoff,ph_bytes,&ph_address))
		mod->phdr=bias+ph_address;
	for(i=0;i<eh.e_phnum;i++){
		uintn_t vaddr,filesz,memsz,map_start,map_file_end,map_mem_end,delta;
		uint64_t file_off;
		void*p;
		int prot;
		if(ph[i].p_type==PT_DYNAMIC){
			if(!range_in_segments(
				ph,eh.e_phnum,(uintn_t)ph[i].p_vaddr,
				(uintn_t)ph[i].p_memsz
			)){
				ldso_error_set(LDSO_ERR_FORMAT,"dynamic segment outside load: ",
					path,NULL);
				unload_failed(mod);
				goto fail;
			}
			mod->dynamic=bias+(uintn_t)ph[i].p_vaddr;
			mod->dynamic_end=mod->dynamic+(uintn_t)ph[i].p_memsz;
		}
		if(ph[i].p_type!=PT_LOAD||!ph[i].p_memsz)continue;
		vaddr=bias+(uintn_t)ph[i].p_vaddr;
		filesz=(uintn_t)ph[i].p_filesz;
		memsz=(uintn_t)ph[i].p_memsz;
		file_off=(uint64_t)ph[i].p_offset;
		prot=prot_of(ph[i].p_flags);
		map_start=page_down(vaddr);
		delta=vaddr-map_start;
		map_mem_end=page_up(vaddr+memsz);
		if(filesz){
			if(file_off<delta){
				ldso_error_set(
					LDSO_ERR_FORMAT,"invalid segment offset: ",
					path,NULL
				);
				unload_failed(mod);
				goto fail;
			}
			map_file_end=page_up(vaddr+filesz);
			p=ldso_mmap(
				(void*)(uintptr_t)map_start,map_file_end-map_start,prot,
				MAP_PRIVATE|MAP_FIXED,fd,file_off-delta
			);
			if(p==MAP_FAILED){
				ldso_error_set(LDSO_ERR_MEMORY,"cannot map segment: ",path,NULL);
				unload_failed(mod);
				goto fail;
			}
			if(vaddr+filesz<map_file_end&&
				zero_file_tail(vaddr+filesz,map_file_end,prot)!=0){
				ldso_error_set(
					LDSO_ERR_MEMORY,"cannot clear segment tail: ",
					path,NULL
				);
				unload_failed(mod);
				goto fail;
			}
		}else map_file_end=map_start;
		if(map_mem_end>map_file_end){
			p=ldso_mmap(
				(void*)(uintptr_t)map_file_end,map_mem_end-map_file_end,prot,
				MAP_PRIVATE|MAP_FIXED|MAP_ANONYMOUS,-1,0
			);
			if(p==MAP_FAILED){
				ldso_error_set(LDSO_ERR_MEMORY,"cannot map BSS: ",path,NULL);
				unload_failed(mod);
				goto fail;
			}
		}
	}
	ldso_close(fd);
	if(!mod->dynamic){
		ldso_error_set(LDSO_ERR_FORMAT,"object has no dynamic segment: ",path,NULL);
		unload_failed(mod);
		return -1;
	}
	return 0;
fail:
	if(fd>=0)ldso_close(fd);
	return -1;
}
