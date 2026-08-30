/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"

extern ldso_module ldso_mods[LDSO_MAX_MODULES];
extern size_t ldso_mod_count;

static uintn_t aux_get(uintn_t*auxv,uintn_t key){
	size_t i;
	for(i=0;;i+=2){
		if(auxv[i]==AT_NULL)return 0;
		if(auxv[i]==key)return auxv[i+1];
	}
}

static uintn_t*find_auxv(uintn_t*sp){
	uintn_t argc=sp[0];
	uintn_t*p=sp+1+argc+1;
	while(*p)p++;
	return p+1;
}

static int add_module(ldso_module*mod){
	if(ldso_mod_count>=LDSO_MAX_MODULES)return -1;
	ldso_mods[ldso_mod_count++]=*mod;
	return 0;
}

static int load_needed(ldso_module*mod){
	Elf_Dyn*dyn;
	char path[LDSO_PATH_MAX];
	for(dyn=(Elf_Dyn*)mod->dynamic;dyn->d_tag!=DT_NULL;dyn++){
		ldso_module dep;
		const char*name;
		size_t i;
		int already=0;
		if(dyn->d_tag!=DT_NEEDED)continue;
		name=mod->strtab+(size_t)dyn->d_un.d_val;
		for(i=0;i<ldso_mod_count;i++){
			const char*existing=ldso_mods[i].name;
			const char*base=existing;
			const char*slash;
			for(slash=existing;*slash;slash++)if(*slash=='/')base=slash+1;
			if(ldso_strcmp(base,name)==0){already=1;break;}
		}
		if(already)continue;
		if(ldso_strlen(LDSO_LIB_PREFIX)+ldso_strlen(name)+1>sizeof(path))
			return -1;
		ldso_strcpy(path,LDSO_LIB_PREFIX);
		ldso_strcpy(path+ldso_strlen(LDSO_LIB_PREFIX),name);
		if(ldso_load_path(path,&dep)!=0)return -1;
		if(ldso_parse_dynamic(&dep)!=0)return -1;
		if(add_module(&dep)!=0)return -1;
		if(load_needed(&ldso_mods[ldso_mod_count-1])!=0)return -1;
	}
	return 0;
}

static uintn_t compute_main_bias(uintn_t at_phdr,uintn_t at_phnum){
	Elf_Phdr*ph=(Elf_Phdr*)(uintptr_t)at_phdr;
	size_t i;
	for(i=0;i<at_phnum;i++)
		if(ph[i].p_type==PT_PHDR)
			return at_phdr-(uintn_t)ph[i].p_vaddr;
	for(i=0;i<at_phnum;i++){
		Elf_Ehdr*hdr;
		uintn_t bias;
		if(ph[i].p_type!=PT_LOAD||ph[i].p_offset!=0)continue;
		bias=at_phdr-(uintn_t)ph[i].p_vaddr;
		hdr=(Elf_Ehdr*)(uintptr_t)(bias+(uintn_t)ph[i].p_vaddr);
		if(ldso_check_eh(hdr)==0&&
			bias+(uintn_t)ph[i].p_vaddr+(uintn_t)hdr->e_phoff-
				(uintn_t)ph[i].p_offset==at_phdr)
			return bias;
	}
	return 0;
}

static Elf_Addr find_main_dynamic(uintn_t bias,uintn_t at_phdr,uintn_t at_phnum){
	Elf_Phdr*ph=(Elf_Phdr*)(uintptr_t)at_phdr;
	size_t i;
	for(i=0;i<at_phnum;i++)
		if(ph[i].p_type==PT_DYNAMIC)
			return bias+(Elf_Addr)ph[i].p_vaddr;
	return 0;
}

int ldso_main(void*sp_arg){
	uintn_t*sp=(uintn_t*)sp_arg;
	uintn_t*auxv;
	uintn_t at_phdr,at_phnum,at_entry;
	ldso_module main_mod;
	size_t i;
	void(*entry)(void*);

	auxv=find_auxv(sp);
	at_phdr=aux_get(auxv,AT_PHDR);
	at_phnum=aux_get(auxv,AT_PHNUM);
	at_entry=aux_get(auxv,AT_ENTRY);
	if(!at_phdr||!at_phnum||!at_entry){
		ldso_write_err("ld.so: missing auxv\n");
		ldso_exit(127);
	}

	ldso_memset(&main_mod,0,sizeof(main_mod));
	main_mod.name="";
	main_mod.base=compute_main_bias(at_phdr,at_phnum);
	main_mod.dynamic=find_main_dynamic(main_mod.base,at_phdr,at_phnum);
	if(!main_mod.dynamic){
		ldso_write_err("ld.so: main has no PT_DYNAMIC\n");
		ldso_exit(127);
	}
	if(ldso_parse_dynamic(&main_mod)!=0)ldso_exit(127);
	if(add_module(&main_mod)!=0)ldso_exit(127);
	if(load_needed(&ldso_mods[0])!=0)ldso_exit(127);

	for(i=1;i<ldso_mod_count;i++)
		if(ldso_relocate(&ldso_mods[i])!=0)ldso_exit(127);
	if(ldso_relocate(&ldso_mods[0])!=0)ldso_exit(127);

	for(i=ldso_mod_count;i>1;i--)ldso_run_init(&ldso_mods[i-1]);
	ldso_run_init(&ldso_mods[0]);

	entry=(void(*)(void*))at_entry;
	entry(sp_arg);
	ldso_exit(0);
	return 0;
}

void ldso_start(void*sp){
	ldso_main(sp);
}
