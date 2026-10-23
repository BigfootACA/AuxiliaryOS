/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"

ldso_module ldso_mods[LDSO_MAX_MODULES];
size_t ldso_mod_count;

int ldso_parse_dynamic(ldso_module*mod){
	Elf_Dyn*dyn;
	size_t rela_size=0,plt_rela_size=0;
	if(!mod||!mod->dynamic)return -1;
	for(dyn=(Elf_Dyn*)mod->dynamic;dyn->d_tag!=DT_NULL;dyn++){
		switch(dyn->d_tag){
		case DT_SYMTAB:
			mod->symtab=(Elf_Sym*)(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_STRTAB:
			mod->strtab=(const char*)(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_HASH:
			mod->hashtab=(uint32_t*)(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		/* AArch64 uses RELA; ARM32 uses REL entries with implicit addends. */
#if __SIZEOF_POINTER__==8
		case DT_RELA:
			mod->rela=(Elf_Rela*)(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_RELASZ:
			rela_size=(size_t)dyn->d_un.d_val;
			break;
#else
		case DT_REL:
			mod->rela=(Elf_Rela*)(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_RELSZ:
			rela_size=(size_t)dyn->d_un.d_val;
			break;
#endif
		case DT_JMPREL:
			mod->jmprel=(Elf_Rela*)(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_PLTRELSZ:
			plt_rela_size=(size_t)dyn->d_un.d_val;
			break;
		case DT_INIT:
			mod->init=(void(*)(void))(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_INIT_ARRAY:
			mod->init_array=(void(**)(void))(mod->base+(uintn_t)dyn->d_un.d_ptr);
			break;
		case DT_INIT_ARRAYSZ:
			mod->init_array_count=(size_t)dyn->d_un.d_val/sizeof(void*);
			break;
		default:break;
		}
	}
	if(mod->rela&&rela_size)mod->rela_count=rela_size/sizeof(Elf_Rela);
	if(mod->jmprel&&plt_rela_size)mod->jmprel_count=plt_rela_size/sizeof(Elf_Rela);
	return 0;
}

static uint32_t elf_hash(const char*name){
	uint32_t h=0,g;
	while(*name){
		h=(h<<4)+(unsigned char)*name++;
		g=h&0xf0000000u;
		if(g)h^=g>>24;
		h&=~g;
	}
	return h;
}

Elf_Addr ldso_find_sym(const char*name,ldso_module**owner){
	uint32_t hash=elf_hash(name);
	size_t mi;
	if(owner)*owner=NULL;
	for(mi=0;mi<ldso_mod_count;mi++){
		ldso_module*mod=&ldso_mods[mi];
		uint32_t nbucket,nchain,*buckets,*chains,idx;
		if(!mod->symtab||!mod->strtab||!mod->hashtab)continue;
		nbucket=mod->hashtab[0];
		nchain=mod->hashtab[1];
		buckets=mod->hashtab+2;
		chains=buckets+nbucket;
		if(!nbucket)continue;
		idx=buckets[hash%nbucket];
		while(idx!=0&&idx<nchain){
			Elf_Sym*sym=&mod->symtab[idx];
			const char*sname=mod->strtab+sym->st_name;
			if(ldso_strcmp(sname,name)==0){
				unsigned bind=ELF_ST_BIND(sym->st_info);
				unsigned type=ELF_ST_TYPE(sym->st_info);
				if(sym->st_shndx==SHN_UNDEF)break;
				if(bind!=STB_GLOBAL&&bind!=STB_WEAK){
					idx=chains[idx];
					continue;
				}
				if(type==STT_NOTYPE||type==STT_OBJECT||type==STT_FUNC||
					type==STT_COMMON||type==STT_TLS){
					if(owner)*owner=mod;
					return mod->base+(Elf_Addr)sym->st_value;
				}
			}
			idx=chains[idx];
		}
	}
	return 0;
}

/*
 * A module's relocations name the same symbols over and over, memcpy and
 * malloc among them: what a symbol index resolved to is kept, by index, for
 * the rest of the module's pass. Index 0 is never looked up, so it marks a
 * free slot.
 */
#define LDSO_SYM_CACHE 1024U

static uint32_t ldso_sym_cache_index[LDSO_SYM_CACHE];
static Elf_Addr ldso_sym_cache_value[LDSO_SYM_CACHE];

static Elf_Addr ldso_find_module_sym(ldso_module*mod,uint32_t sym){
	uint32_t slot=sym%LDSO_SYM_CACHE;
	Elf_Addr value;
	if(ldso_sym_cache_index[slot]==sym)return ldso_sym_cache_value[slot];
	value=ldso_find_sym(mod->strtab+mod->symtab[sym].st_name,NULL);
	ldso_sym_cache_index[slot]=sym;
	ldso_sym_cache_value[slot]=value;
	return value;
}

static int apply_rela(ldso_module*mod,Elf_Rela*rela,size_t count){
	size_t i;
	for(i=0;i<count;i++){
		uint32_t type=ELF_R_TYPE(rela[i].r_info);
		uint32_t sym=ELF_R_SYM(rela[i].r_info);
		Elf_Addr*where=(Elf_Addr*)(mod->base+(uintn_t)rela[i].r_offset);
		Elf_Addr value=0;
#if __SIZEOF_POINTER__==8
		Elf_Addr addend=rela[i].r_addend;
#else
		Elf_Addr addend=0;
#endif
		if(sym){
			value=ldso_find_module_sym(mod,sym);
			if(!value&&ELF_ST_BIND(mod->symtab[sym].st_info)!=STB_WEAK){
				ldso_write_err("ld.so: undefined symbol: ");
				ldso_write_err(mod->strtab+mod->symtab[sym].st_name);
				ldso_write_err("\n");
				return -1;
			}
		}
		switch(type){
		case LDSO_R_RELATIVE:
#if __SIZEOF_POINTER__==8
			*where=mod->base+addend;
#else
			*where=mod->base+*where;
#endif
			break;
		case LDSO_R_GLOB_DAT:
		case LDSO_R_JUMP_SLOT:
		case LDSO_R_ABS:
			*where=value+addend;
			break;
		case 0:
			break;
		default:
			ldso_write_err("ld.so: unsupported reloc\n");
			return -1;
		}
	}
	return 0;
}

int ldso_relocate(ldso_module*mod){
	if(!mod||mod->relocated)return 0;
	/* Indices are the module's own: what another module's pass kept means nothing here. */
	ldso_memset(ldso_sym_cache_index,0,sizeof(ldso_sym_cache_index));
	if(mod->rela&&apply_rela(mod,mod->rela,mod->rela_count)!=0)return -1;
	if(mod->jmprel&&apply_rela(mod,mod->jmprel,mod->jmprel_count)!=0)return -1;
	mod->relocated=true;
	return 0;
}

void ldso_run_init(ldso_module*mod){
	size_t i;
	if(!mod)return;
	if(mod->init)mod->init();
	for(i=0;i<mod->init_array_count;i++)
		if(mod->init_array[i])mod->init_array[i]();
}
