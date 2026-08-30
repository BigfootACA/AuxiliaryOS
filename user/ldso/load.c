/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"
#include<sys/mman.h>
#include<fcntl.h>

#define LDSO_PHDR_MAX 64

int ldso_check_eh(const Elf_Ehdr*eh){
	if(eh->e_ident[0]!=ELFMAG0||eh->e_ident[1]!=ELFMAG1||
		eh->e_ident[2]!=ELFMAG2||eh->e_ident[3]!=ELFMAG3)return -1;
	if(eh->e_type!=ET_DYN&&eh->e_type!=ET_EXEC)return -1;
	return 0;
}

static int ldso_open(const char*path){
	return (int)ldso_syscall(
		SYS_openat,(intn_t)AT_FDCWD,(intn_t)(uintptr_t)path,O_RDONLY,0,0,0
	);
}

static void ldso_close(int fd){
	(void)ldso_syscall(SYS_close,fd,0,0,0,0,0);
}

static intn_t ldso_pread(int fd,void*buf,size_t len,uint64_t off){
	if(ldso_syscall(SYS_lseek,fd,(intn_t)off,0,0,0,0)<0)return -1;
	return ldso_syscall(SYS_read,fd,(intn_t)(uintptr_t)buf,(intn_t)len,0,0,0);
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

static uintn_t page_down(uintn_t v){return v&~(uintn_t)(PAGE_SIZE-1);}
static uintn_t page_up(uintn_t v){return (v+PAGE_SIZE-1)&~(uintn_t)(PAGE_SIZE-1);}

static int prot_of(uint32_t pflags){
	int prot=0;
	if(pflags&PF_R)prot|=PROT_READ;
	if(pflags&PF_W)prot|=PROT_WRITE;
	if(pflags&PF_X)prot|=PROT_EXEC;
	return prot;
}

int ldso_load_path(const char*path,ldso_module*mod){
	int fd;
	Elf_Ehdr eh;
	Elf_Phdr ph[LDSO_PHDR_MAX];
	size_t i;
	uintn_t min_v=~(uintn_t)0,max_v=0,span,bias;
	void*reserve;

	ldso_memset(mod,0,sizeof(*mod));
	mod->name=path;
	fd=ldso_open(path);
	if(fd<0){
		ldso_write_err("ld.so: cannot open ");
		ldso_write_err(path);
		ldso_write_err("\n");
		return -1;
	}
	if(ldso_pread(fd,&eh,sizeof(eh),0)!=(intn_t)sizeof(eh)||ldso_check_eh(&eh)!=0){
		ldso_close(fd);
		return -1;
	}
	if(eh.e_phnum==0||eh.e_phnum>LDSO_PHDR_MAX){
		ldso_close(fd);
		return -1;
	}
	if(ldso_pread(fd,ph,eh.e_phnum*sizeof(Elf_Phdr),eh.e_phoff)!=
		(intn_t)(eh.e_phnum*sizeof(Elf_Phdr))){
		ldso_close(fd);
		return -1;
	}
	for(i=0;i<eh.e_phnum;i++){
		uintn_t start,end;
		if(ph[i].p_type!=PT_LOAD)continue;
		start=(uintn_t)ph[i].p_vaddr;
		end=start+(uintn_t)ph[i].p_memsz;
		if(start<min_v)min_v=start;
		if(end>max_v)max_v=end;
	}
	if(max_v<=min_v){
		ldso_close(fd);
		return -1;
	}
	min_v=page_down(min_v);
	max_v=page_up(max_v);
	span=max_v-min_v;
	reserve=ldso_mmap(NULL,span,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(reserve==MAP_FAILED){
		ldso_close(fd);
		return -1;
	}
	bias=(uintn_t)(uintptr_t)reserve-min_v;
	mod->base=bias;
	for(i=0;i<eh.e_phnum;i++){
		uintn_t vaddr,filesz,memsz,map_start,map_file_end,map_mem_end,delta;
		uint64_t file_off;
		void*p;
		int prot;
		if(ph[i].p_type==PT_DYNAMIC)
			mod->dynamic=bias+(uintn_t)ph[i].p_vaddr;
		if(ph[i].p_type!=PT_LOAD)continue;
		vaddr=bias+(uintn_t)ph[i].p_vaddr;
		filesz=(uintn_t)ph[i].p_filesz;
		memsz=(uintn_t)ph[i].p_memsz;
		file_off=(uint64_t)ph[i].p_offset;
		prot=prot_of(ph[i].p_flags);
		map_start=page_down(vaddr);
		delta=vaddr-map_start;
		map_mem_end=page_up(vaddr+memsz);
		if(filesz){
			map_file_end=page_up(vaddr+filesz);
			p=ldso_mmap(
				(void*)(uintptr_t)map_start,map_file_end-map_start,prot,
				MAP_PRIVATE|MAP_FIXED,fd,file_off-delta
			);
			if(p==MAP_FAILED){
				ldso_close(fd);
				return -1;
			}
			/* Zero the tail of the last file page past p_filesz (ELF BSS). */
			if((vaddr+filesz)<map_file_end&&(prot&PROT_WRITE))
				ldso_memset(
					(void*)(uintptr_t)(vaddr+filesz),0,
					map_file_end-(vaddr+filesz)
				);
		}else map_file_end=map_start;
		if(map_mem_end>map_file_end){
			p=ldso_mmap(
				(void*)(uintptr_t)map_file_end,map_mem_end-map_file_end,prot,
				MAP_PRIVATE|MAP_FIXED|MAP_ANONYMOUS,-1,0
			);
			if(p==MAP_FAILED){
				ldso_close(fd);
				return -1;
			}
		}
	}
	ldso_close(fd);
	if(!mod->dynamic)return -1;
	return 0;
}
