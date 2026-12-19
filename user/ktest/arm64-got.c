/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<dlfcn.h>
#include<elf.h>
#include<link.h>
#include"arm64-context.h"

typedef struct got_module{
	uintptr_t base;
	const char*name;
	unsigned char*image;
	size_t size,count,strings_size;
	Elf64_Ehdr*eh;
	Elf64_Shdr*sections;
	Elf64_Sym*symbols;
	const char*strings;
}got_module;

typedef struct got_modules{
	got_module entries[32];
	size_t count;
}got_modules;

static int collect(struct dl_phdr_info*info,size_t size,void*arg){
	got_modules*all=arg;
	(void)size;
	if(all->count==32)return 1;
	all->entries[all->count++]=(got_module){
		.base=info->dlpi_addr,.name=info->dlpi_name,
	};
	return 0;
}

static bool section_ok(const got_module*m,const Elf64_Shdr*s){
	return s->sh_offset<=m->size&&s->sh_size<=m->size-s->sh_offset;
}

static bool load_module(got_module*m){
	FILE*f=fopen(m->name&&*m->name?m->name:ktest_arm64_context_executable,"rb");
	long size;
	if(!f)return false;
	if(fseek(f,0,SEEK_END)){fclose(f);return false;}
	size=ftell(f);
	if(size<(long)sizeof(Elf64_Ehdr)||size>16*1024*1024||fseek(f,0,SEEK_SET)){
		fclose(f);
		return false;
	}
	m->size=(size_t)size;
	m->image=malloc(m->size);
	bool good=m->image&&fread(m->image,1,m->size,f)==m->size;
	fclose(f);
	if(!good)return false;
	m->eh=(void*)m->image;
	if(memcmp(m->eh->e_ident,ELFMAG,SELFMAG)||m->eh->e_ident[EI_CLASS]!=ELFCLASS64||
		m->eh->e_shentsize!=sizeof(Elf64_Shdr)||!m->eh->e_shnum||
		m->eh->e_shoff>m->size||
		m->eh->e_shnum>(m->size-m->eh->e_shoff)/sizeof(Elf64_Shdr))return false;
	m->sections=(void*)(m->image+m->eh->e_shoff);
	for(unsigned i=0;i<m->eh->e_shnum;i++){
		Elf64_Shdr*s=&m->sections[i];
		if(s->sh_type!=SHT_DYNSYM)continue;
		if(!section_ok(m,s)||s->sh_entsize!=sizeof(Elf64_Sym)||
			s->sh_link>=m->eh->e_shnum)return false;
		Elf64_Shdr*strings=&m->sections[s->sh_link];
		if(!section_ok(m,strings))return false;
		m->symbols=(void*)(m->image+s->sh_offset);
		m->count=s->sh_size/sizeof(Elf64_Sym);
		m->strings=(void*)(m->image+strings->sh_offset);
		m->strings_size=strings->sh_size;
		return true;
	}
	return false;
}

static const char*symbol_name(got_module*m,const Elf64_Sym*s){
	if(s->st_name>=m->strings_size)return NULL;
	const char*name=m->strings+s->st_name;
	return memchr(name,0,m->strings_size-s->st_name)?name:NULL;
}

/* Scan immutable ELF symbol tables, independently of the relocation loop. */
static bool resolve(got_modules*all,const char*name,uintptr_t*value){
	for(size_t i=0;i<all->count;i++){
		got_module*m=&all->entries[i];
		for(size_t j=1;j<m->count;j++){
			Elf64_Sym*s=&m->symbols[j];
			unsigned bind=ELF64_ST_BIND(s->st_info),visibility=ELF64_ST_VISIBILITY(s->st_other);
			if(s->st_shndx==SHN_UNDEF||bind==STB_LOCAL||
				visibility==STV_HIDDEN||visibility==STV_INTERNAL)continue;
			const char*candidate=symbol_name(m,s);
			if(!candidate||strcmp(candidate,name))continue;
			*value=s->st_value+(s->st_shndx==SHN_ABS?0:m->base);
			return true;
		}
	}
	/* The static loader's private exports are absent from dl_iterate_phdr. */
	if(!strncmp(name,"__ldso_",7)){
		*value=(uintptr_t)dlsym(RTLD_DEFAULT,name);
		return *value!=0;
	}
	return false;
}

static bool is_got(got_module*m,uint64_t offset){
	if(m->eh->e_shstrndx>=m->eh->e_shnum)return false;
	Elf64_Shdr*strings=&m->sections[m->eh->e_shstrndx];
	if(!section_ok(m,strings))return false;
	for(unsigned i=0;i<m->eh->e_shnum;i++){
		Elf64_Shdr*s=&m->sections[i];
		if(s->sh_name>=strings->sh_size||offset<s->sh_addr||
			offset-s->sh_addr>=s->sh_size)continue;
		const char*name=(void*)(m->image+strings->sh_offset+s->sh_name);
		if(memchr(name,0,strings->sh_size-s->sh_name)&&
			(!strcmp(name,".got")||!strcmp(name,".got.plt")))return true;
	}
	return false;
}

int ktest_arm64_got_check(void){
	got_modules all={0};
	int checked=0,result=-1;
	uintptr_t mbtowc_address=0;
	bool saw_mbtowc=false;
	if(dl_iterate_phdr(collect,&all)||!all.count)goto out;
	for(size_t i=0;i<all.count;i++)if(!load_module(&all.entries[i]))goto out;
	if(!resolve(&all,"mbtowc",&mbtowc_address))goto out;
	for(size_t i=0;i<all.count;i++){
		got_module*m=&all.entries[i];
		for(unsigned j=0;j<m->eh->e_shnum;j++){
			Elf64_Shdr*s=&m->sections[j];
			if(s->sh_type!=SHT_RELA)continue;
			if(!section_ok(m,s)||s->sh_entsize!=sizeof(Elf64_Rela))goto out;
			Elf64_Rela*rel=(void*)(m->image+s->sh_offset);
			for(size_t k=0;k<s->sh_size/sizeof(*rel);k++){
				if(!is_got(m,rel[k].r_offset))continue;
				unsigned type=ELF64_R_TYPE(rel[k].r_info),index=ELF64_R_SYM(rel[k].r_info);
				uintptr_t expected=0;
				if(type==R_AARCH64_RELATIVE)expected=m->base+rel[k].r_addend;
				else if(type==R_AARCH64_GLOB_DAT||type==R_AARCH64_JUMP_SLOT||type==R_AARCH64_ABS64){
					if(index>=m->count)goto out;
					Elf64_Sym*sym=&m->symbols[index];
					const char*name=symbol_name(m,sym);
					if(!name)goto out;
					if(!resolve(&all,name,&expected)&&ELF64_ST_BIND(sym->st_info)!=STB_WEAK)goto out;
					expected+=rel[k].r_addend;
				}else goto out;
				uintptr_t actual=*(volatile uintptr_t*)(m->base+rel[k].r_offset);
				if(actual!=expected){
					fprintf(stderr,"GOT mismatch: %s offset=%#llx actual=%#lx expected=%#lx\n",
						m->name,(unsigned long long)rel[k].r_offset,(unsigned long)actual,(unsigned long)expected);
					goto out;
				}
				if(expected==mbtowc_address)saw_mbtowc=true;
				checked++;
			}
		}
	}
	if(checked>=32&&saw_mbtowc)result=checked;
out:
	for(size_t i=0;i<all.count;i++)free(all.entries[i].image);
	return result;
}
