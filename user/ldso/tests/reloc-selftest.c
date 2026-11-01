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
static uintn_t fake_export;

int ldso_strcmp(const char*a,const char*b){return strcmp(a,b);}
void*ldso_memcpy(void*dst,const void*src,size_t n){return memcpy(dst,src,n);}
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
	return fake_export;
}

static void test_copy_reloc(void(*check)(bool,const char*)){
	size_t page=(size_t)getauxval(AT_PAGESZ);
	uint8_t*memory=mmap(NULL,page,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	Elf_Rela rel={0};
	Elf_Sym symbols[2]={0},source_symbols[2]={0};
	uint32_t root_hash[4]={1,2,1,0},source_hash[4]={1,2,1,0};
	ldso_module mod={.name="copy test",.used=true,.executable=true,.segment_count=1,
		.symtab=symbols,.sym_count=2,.hashtab=root_hash};
	ldso_module source_mod={.name="copy source",.used=true,.segment_count=1,
		.symtab=source_symbols,.sym_count=2,.hashtab=source_hash};
	uint32_t source=0x12345678U;
	if(memory==MAP_FAILED){check(false,"map copy relocation fixture");return;}
	mod.base=(uintn_t)memory;
	mod.strtab=(char*)memory+192;
	memcpy((char*)mod.strtab,"copy_target",sizeof("copy_target"));
	source_mod.strtab=mod.strtab;
	mod.segments[0]=(ldso_segment){.memsz=page,.flags=PF_R|PF_W};
	source_mod.base=mod.base;
	source_mod.segments[0]=mod.segments[0];
	symbols[1].st_name=1;
	symbols[1].st_info=ELF32_ST_INFO(STB_GLOBAL,STT_OBJECT);
	symbols[1].st_shndx=1;
	symbols[1].st_size=sizeof(source);
	source_symbols[1]=symbols[1];
	source_symbols[1].st_value=128;
	memcpy(memory+128,&source,sizeof(source));
	mod.scope[0]=&mod;
	mod.scope[1]=&source_mod;
	mod.scope_count=2;
	rel.r_offset=64;
#if __SIZEOF_POINTER__==8
	rel.r_info=((uint64_t)1<<32)|LDSO_R_COPY;
#else
	rel.r_info=(1U<<8)|LDSO_R_COPY;
#endif
	mod.rela=&rel;mod.rela_count=1;
	check(ldso_relocate(&mod)==0&&
		!memcmp(memory+rel.r_offset,&source,sizeof(source)),
		"copy relocation resolves its source outside the executable");
	mod.relocated=false;
	memset(memory+64,0,sizeof(source));
	rel.r_offset=page-sizeof(source);
	fake_export=(uintn_t)(memory+128);
	check(ldso_relocate(&mod)==0&&
		!memcmp(memory+rel.r_offset,&source,sizeof(source)),
		"copy relocation uses the object size at the segment end");
	fake_export=0;
	munmap(memory,page);
}

void test_reloc_cache(void(*check)(bool,const char*)){
	test_copy_reloc(check);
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
	fake_export=0x1234;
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
