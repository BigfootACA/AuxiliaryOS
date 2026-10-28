/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Keep the tested relocation loop identical without hooks in the loader. */
#include"../reloc.c"
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/wait.h>
#include<sys/auxv.h>
#include<unistd.h>

static void*protected_page;
static size_t protected_size;
static int protect_result;

int ldso_strcmp(const char*a,const char*b){return strcmp(a,b);}
void ldso_strlcpy(char*dst,const char*src,size_t size){snprintf(dst,size,"%s",src);}
void ldso_error_set(int error,const char*a,const char*b,const char*c){
	(void)error,(void)a,(void)b,(void)c;
}
void ldso_lock(void){}
void ldso_unlock(void){}
ldso_module*ldso_global_next(unsigned long long*after){(void)after;return NULL;}
uintn_t ldso_find_export(const char*name){
	(void)name;
	if(protected_page)protect_result=mprotect(protected_page,protected_size,PROT_READ);
	return 0x1234;
}

void test_reloc_cache(void(*check)(bool,const char*)){
	size_t page=(size_t)getauxval(AT_PAGESZ);
	Elf_Addr*memory=mmap(NULL,page*2,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
	Elf_Rela rel[2]={0};
	Elf_Sym symbols[2]={0};
	ldso_module mod={.name="cache test",.used=true,.segment_count=1,
		.symtab=symbols,.sym_count=2,.rela=rel,.rela_count=2};
	pid_t pid;
	int status=0;
	if(memory==MAP_FAILED){check(false,"map relocation protection fixture");return;}
	mod.base=(uintn_t)memory;
	mod.strtab=(char*)memory+128;
	memcpy((char*)mod.strtab,"target",sizeof("target"));
	mod.segments[0]=(ldso_segment){.memsz=page*2,.flags=PF_R|PF_W};
	rel[0].r_offset=0;
	rel[1].r_offset=page;
#if __SIZEOF_POINTER__==8
	rel[0].r_info=((uint64_t)1<<32)|LDSO_R_GLOB_DAT;
	rel[1].r_info=LDSO_R_RELATIVE;
	rel[1].r_addend=64;
#else
	rel[0].r_info=(1U<<8)|LDSO_R_GLOB_DAT;
	rel[1].r_info=LDSO_R_RELATIVE;
#endif
	protected_page=(char*)memory+page;
	protected_size=page;
	pid=fork();
	if(pid==0){
		protect_result=-1;
		(void)ldso_relocate(&mod);
		_exit(protect_result?20:21);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)&&
		WTERMSIG(status)==SIGSEGV&&memory[0]==0x1234&&memory[page/sizeof(*memory)]==0,
		"mprotect tightening between relocations still faults after a cached segment hit");
	protected_page=NULL;
	mod.relocated=false;
	check(ldso_relocate(&mod)==0,"a fresh relocation call writes the writable mapping");
	check(mprotect(memory,page*2,PROT_READ)==0,"tighten the relocated mapping like RELRO");
	pid=fork();
	if(pid==0){mod.relocated=false;(void)ldso_relocate(&mod);_exit(22);}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFSIGNALED(status)&&
		WTERMSIG(status)==SIGSEGV,
		"a fresh relocation call cannot bypass read-only protection");
	munmap(memory,page*2);
	check(mmap(memory,page*2,PROT_READ|PROT_WRITE,
		MAP_SHARED|MAP_ANONYMOUS|MAP_FIXED,-1,0)==memory,
		"reuse exactly the same address range for a different mapping");
	memcpy((char*)mod.strtab,"target",sizeof("target"));
	mod.relocated=false;
	mod.segments[0].flags=PF_R;
	check(ldso_relocate(&mod)<0&&memory[0]==0,
		"address reuse does not reuse a previous call's writable range");
	mod.segments[0].flags=PF_R|PF_W;
	check(ldso_relocate(&mod)==0&&memory[0]==0x1234,
		"the reused mapping relocates after its own segment is made writable");
	munmap(memory,page*2);
}
