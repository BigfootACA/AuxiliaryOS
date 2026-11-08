/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"

ldso_module ldso_mods[LDSO_MAX_MODULES];
size_t ldso_mod_count;

int ldso_module_readable(
	const ldso_module*mod,uintn_t address,size_t size,uintn_t*end
){
	if(!mod||!mod->used)return 0;
	for(size_t i=0;i<mod->segment_count;i++){
		const ldso_segment*segment=&mod->segments[i];
		uintn_t start,end_address;
		if(segment->vaddr>~(uintn_t)0-mod->base)continue;
		start=mod->base+segment->vaddr;
		if(segment->memsz>~(uintn_t)0-start)continue;
		end_address=start+segment->memsz;
		if(address<start||address>end_address)continue;
		if(size>end_address-address)continue;
		if(end)*end=end_address;
		return 1;
	}
	return 0;
}

static int writable_range(
	const ldso_module*mod,uintn_t address,size_t size,uintn_t*begin,uintn_t*end
){
	if(!mod||!mod->used)return 0;
	for(size_t i=0;i<mod->segment_count;i++){
		const ldso_segment*segment=&mod->segments[i];
		uintn_t start,end_address;
		if(!(segment->flags&PF_W))continue;
		if(segment->vaddr>~(uintn_t)0-mod->base)continue;
		start=mod->base+segment->vaddr;
		if(segment->memsz>~(uintn_t)0-start)continue;
		end_address=start+segment->memsz;
		if(address<start||address>end_address)continue;
		if(size>end_address-address)continue;
		if(begin)*begin=start;
		if(end)*end=end_address;
		return 1;
	}
	return 0;
}

int ldso_module_writable(const ldso_module*mod,uintn_t address,size_t size){
	return writable_range(mod,address,size,NULL,NULL);
}

static int dynamic_address(ldso_module*mod,Elf_Addr offset,uintn_t*address){
	if(offset>~(uintn_t)0-mod->base)return -1;
	*address=mod->base+(uintn_t)offset;
	return 0;
}

int ldso_module_string(
	const ldso_module*mod,size_t offset,const char**string
){
	uintn_t address,end;
	const char*start,*text;
	if(!mod->strtab)return -1;
	address=(uintn_t)mod->strtab;
	if(offset>~(uintn_t)0-address)return -1;
	address+=offset;
	if(!ldso_module_readable(mod,address,1,&end))return -1;
	start=(const char*)address;
	text=start;
	while(address<end&&*text){text++;address++;}
	if(address>=end)return -1;
	if(string)*string=start;
	return 0;
}

static int sysv_symbol_count(
	const ldso_module*mod,const uint32_t*hash,size_t*count
){
	size_t bytes,total;
	uint32_t buckets,symbols;
	if(!ldso_module_readable(mod,(uintn_t)hash,sizeof(uint32_t)*2,NULL))
		return -1;
	buckets=hash[0];
	symbols=hash[1];
	if(!buckets)return -1;
	if(buckets>~(size_t)0-symbols)return -1;
	total=(size_t)buckets+symbols;
	if(total>((~(size_t)0)/sizeof(uint32_t))-2)return -1;
	bytes=(total+2)*sizeof(uint32_t);
	if(!ldso_module_readable(mod,(uintn_t)hash,bytes,NULL))return -1;
	*count=symbols;
	return 0;
}

static int gnu_symbol_count(
	ldso_module*mod,const uint32_t*hash,size_t*count
){
	uint32_t buckets,first,bloom_words;
	size_t bloom_bytes,bucket_bytes,capacity,total,index;
	uintn_t end;
	const uint8_t*bloom;
	const uint32_t*chain;
	if(!ldso_module_readable(
		mod,(uintn_t)hash,sizeof(uint32_t)*4,&end
	))return -1;
	buckets=hash[0];
	first=hash[1];
	bloom_words=hash[2];
	if(!buckets||!first||!bloom_words)return -1;
	if((size_t)bloom_words>~(size_t)0/sizeof(Elf_Addr))return -1;
	bloom_bytes=(size_t)bloom_words*sizeof(Elf_Addr);
	if((size_t)buckets>~(size_t)0/sizeof(uint32_t))return -1;
	bucket_bytes=(size_t)buckets*sizeof(uint32_t);
	if(bloom_bytes>~(size_t)0-bucket_bytes)return -1;
	if(!ldso_module_readable(
		mod,(uintn_t)(hash+4),bloom_bytes+bucket_bytes,&end
	))return -1;
	bloom=(const uint8_t*)(hash+4);
	chain=(const uint32_t*)(bloom+bloom_bytes+bucket_bytes);
	capacity=((size_t)end-(size_t)chain)/sizeof(uint32_t);
	total=first;
	for(uint32_t i=0;i<buckets;i++){
		int terminated=0;
		index=((const uint32_t*)(bloom+bloom_bytes))[i];
		if(!index)continue;
		if(index<first||index-first>=capacity)return -1;
		for(size_t slot=index-first;slot<capacity;slot++){
			if(!(chain[slot]&1))continue;
			if(index+slot-first+1>total)total=index+slot-first+1;
			terminated=1;
			break;
		}
		if(!terminated)return -1;
	}
	mod->gnu_chain_count=capacity;
	*count=total;
	return 0;
}

int ldso_parse_dynamic(ldso_module*mod){
	Elf_Dyn*dyn;
	size_t rela_size=0,plt_rela_size=0;
	size_t soname=0,runpath=0,rpath=0;
	size_t sysv_count=0,gnu_count=0;
	const char*soname_string=NULL;
	int found_null=0;
	uintn_t address;
	if(!mod||!mod->dynamic||mod->dynamic_end<=mod->dynamic||
		mod->dynamic_end-mod->dynamic<sizeof(Elf_Dyn))return -1;
	for(dyn=(Elf_Dyn*)mod->dynamic;
		(uintn_t)dyn<=mod->dynamic_end-sizeof(Elf_Dyn);dyn++){
		if(dyn->d_tag==DT_NULL){
			found_null=1;
			break;
		}
		switch(dyn->d_tag){
		case DT_SYMTAB:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->symtab=(Elf_Sym*)address;
			break;
		case DT_STRTAB:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->strtab=(const char*)address;
			break;
		case DT_HASH:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->hashtab=(uint32_t*)address;
			break;
		case DT_GNU_HASH:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->gnu_hashtab=(uint32_t*)address;
			break;
		case DT_SONAME:
			soname=(size_t)dyn->d_un.d_val;
			break;
		case DT_RUNPATH:
			runpath=(size_t)dyn->d_un.d_val;
			break;
		case DT_RPATH:
			rpath=(size_t)dyn->d_un.d_val;
			break;
		/* RISC-V uses RELA on both XLENs; ARM32 uses REL. */
#if __SIZEOF_POINTER__==8||defined(LDSO_USE_RELA)
		case DT_RELA:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->rela=(Elf_Rela*)address;
			break;
		case DT_RELASZ:
			rela_size=(size_t)dyn->d_un.d_val;
			break;
#else
		case DT_REL:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->rela=(Elf_Rela*)address;
			break;
		case DT_RELSZ:
			rela_size=(size_t)dyn->d_un.d_val;
			break;
#endif
		case DT_JMPREL:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->jmprel=(Elf_Rela*)address;
			break;
		case DT_PLTRELSZ:
			plt_rela_size=(size_t)dyn->d_un.d_val;
			break;
		case DT_INIT:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->init=(void(*)(void))address;
			break;
		case DT_INIT_ARRAY:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->init_array=(void(**)(void))address;
			break;
		case DT_INIT_ARRAYSZ:
			mod->init_array_count=(size_t)dyn->d_un.d_val/sizeof(void*);
			break;
		case DT_FINI:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->fini=(void(*)(void))address;
			break;
		case DT_FINI_ARRAY:
			if(dynamic_address(mod,dyn->d_un.d_ptr,&address)!=0)return -1;
			mod->fini_array=(void(**)(void))address;
			break;
		case DT_FINI_ARRAYSZ:
			mod->fini_array_count=(size_t)dyn->d_un.d_val/sizeof(void*);
			break;
		case DT_FLAGS_1:
			if(dyn->d_un.d_val&DF_1_NODELETE)mod->nodelete=true;
			break;
		default:break;
		}
	}
	if(!found_null||!mod->symtab||!mod->strtab)return -1;
	if(!mod->hashtab&&!mod->gnu_hashtab)return -1;
	if(mod->hashtab&&sysv_symbol_count(mod,mod->hashtab,&sysv_count)!=0)
		return -1;
	if(mod->gnu_hashtab&&gnu_symbol_count(mod,mod->gnu_hashtab,&gnu_count)!=0)
		return -1;
	mod->sym_count=sysv_count?sysv_count:gnu_count;
	if(mod->sym_count>~(size_t)0/sizeof(Elf_Sym))return -1;
	if(!ldso_module_readable(
		mod,(uintn_t)mod->symtab,
		mod->sym_count?mod->sym_count*sizeof(Elf_Sym):1,NULL
	))return -1;
	if(!ldso_module_readable(mod,(uintn_t)mod->strtab,1,NULL))return -1;
	if(mod->rela&&rela_size)mod->rela_count=rela_size/sizeof(Elf_Rela);
	if(mod->jmprel&&plt_rela_size)mod->jmprel_count=plt_rela_size/sizeof(Elf_Rela);
	if(rela_size%sizeof(Elf_Rela)||plt_rela_size%sizeof(Elf_Rela))return -1;
	if(mod->rela&&mod->rela_count&&!ldso_module_readable(
		mod,(uintn_t)mod->rela,mod->rela_count*sizeof(Elf_Rela),NULL
	))return -1;
	if(mod->jmprel&&mod->jmprel_count&&!ldso_module_readable(
		mod,(uintn_t)mod->jmprel,mod->jmprel_count*sizeof(Elf_Rela),NULL
	))return -1;
	if(mod->init_array&&mod->init_array_count&&!ldso_module_readable(
		mod,(uintn_t)mod->init_array,
		mod->init_array_count*sizeof(void*),NULL
	))return -1;
	if(mod->fini_array&&mod->fini_array_count&&!ldso_module_readable(
		mod,(uintn_t)mod->fini_array,
		mod->fini_array_count*sizeof(void*),NULL
	))return -1;
	if((mod->init&&!ldso_module_readable(mod,(uintn_t)mod->init,1,NULL))||
		(mod->fini&&!ldso_module_readable(mod,(uintn_t)mod->fini,1,NULL)))
		return -1;
	if(soname&&ldso_module_string(mod,soname,&soname_string)==0){
		ldso_strlcpy(mod->soname_buf,soname_string,sizeof(mod->soname_buf));
		mod->soname=mod->soname_buf;
	}else if(soname)return -1;
	if(runpath){
		if(ldso_module_string(mod,runpath,&mod->runpath)!=0)return -1;
	}else if(rpath){
		if(ldso_module_string(mod,rpath,&mod->runpath)!=0)return -1;
	}
	for(dyn=(Elf_Dyn*)mod->dynamic;
		(uintn_t)dyn<=mod->dynamic_end-sizeof(Elf_Dyn);dyn++){
		const char*ignored;
		if(dyn->d_tag==DT_NULL)break;
		if(dyn->d_tag!=DT_NEEDED)continue;
		if(ldso_module_string(mod,(size_t)dyn->d_un.d_val,&ignored)!=0)
			return -1;
	}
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

int ldso_symbol_exported(const Elf_Sym*sym){
	unsigned bind=ELF_ST_BIND(sym->st_info);
	unsigned type=ELF_ST_TYPE(sym->st_info);
	unsigned visibility=ELF_ST_VISIBILITY(sym->st_other);
	if(sym->st_shndx==SHN_UNDEF)return 0;
	if(bind!=STB_GLOBAL&&bind!=STB_WEAK)return 0;
	if(visibility==STV_HIDDEN||visibility==STV_INTERNAL)return 0;
	return type==STT_NOTYPE||type==STT_OBJECT||type==STT_FUNC||
		type==STT_COMMON||type==STT_TLS;
}

int ldso_lookup_module(ldso_module*mod,const char*name,Elf_Sym**symbol){
	uint32_t hash=elf_hash(name);
	if(symbol)*symbol=NULL;
	if(!mod||!mod->symtab||!mod->strtab||!name||!*name)return 0;
	if(mod->hashtab){
		uint32_t nbucket=mod->hashtab[0],nchain=mod->hashtab[1];
		uint32_t*buckets=mod->hashtab+2,*chains=buckets+nbucket,index;
		size_t guard=0;
		if(!nbucket)return 0;
		index=buckets[hash%nbucket];
		while(index!=0&&index<nchain&&index<mod->sym_count&&
			guard++<mod->sym_count){
			Elf_Sym*sym=&mod->symtab[index];
			const char*symbol_name;
			if(ldso_module_string(mod,sym->st_name,&symbol_name)!=0)return 0;
			if(ldso_symbol_exported(sym)&&!ldso_strcmp(symbol_name,name)){
				if(symbol)*symbol=sym;
				return 1;
			}
			index=chains[index];
		}
	}
	if(mod->gnu_hashtab){
		const uint32_t*hash_tab=mod->gnu_hashtab;
		uint32_t buckets=hash_tab[0],first=hash_tab[1],bloom_size=hash_tab[2];
		uint32_t bloom_shift=hash_tab[3],word_bits=sizeof(Elf_Addr)*8;
		const Elf_Addr*bloom=(const Elf_Addr*)(hash_tab+4);
		const uint32_t*bucket=hash_tab+4+
			bloom_size*(sizeof(Elf_Addr)/sizeof(uint32_t));
		const uint32_t*chain=bucket+buckets;
		Elf_Addr word;
		Elf_Addr mask=((Elf_Addr)1<<(hash%word_bits))|
			((Elf_Addr)1<<((hash>>bloom_shift)%word_bits));
		uint32_t index;
		if(!buckets||!bloom_size)return 0;
		word=bloom[(hash/word_bits)%bloom_size];
		if((word&mask)!=mask)return 0;
		index=bucket[hash%buckets];
		if(index<first||index>=mod->sym_count||
			index-first>=mod->gnu_chain_count)return 0;
		while(index<mod->sym_count){
			size_t offset=index-first;
			uint32_t slot;
			Elf_Sym*sym=&mod->symtab[index];
			const char*symbol_name;
			if(offset>=mod->gnu_chain_count)return 0;
			slot=chain[offset];
			if(ldso_module_string(mod,sym->st_name,&symbol_name)!=0)return 0;
			if((slot|1)==(hash|1)){
				if(ldso_symbol_exported(sym)&&
					!ldso_strcmp(symbol_name,name)){
					if(symbol)*symbol=sym;
					return 1;
				}
			}
			if(slot&1)break;
			index++;
		}
	}
	return 0;
}

int ldso_lookup_global(const char*name,ldso_module**owner,Elf_Sym**symbol){
	ldso_module*mod;
	unsigned long long after=0;
	if(owner)*owner=NULL;
	if(symbol)*symbol=NULL;
	while((mod=ldso_global_next(&after))){
		if(ldso_lookup_module(mod,name,symbol)){
			if(owner)*owner=mod;
			return 1;
		}
	}
	return 0;
}

int ldso_lookup_group(
	ldso_module*root,const char*name,ldso_module**owner,Elf_Sym**symbol
){
	if(owner)*owner=NULL;
	if(symbol)*symbol=NULL;
	if(!root||!root->used)return 0;
	if(ldso_lookup_module(root,name,symbol)){
		if(owner)*owner=root;
		return 1;
	}
	for(size_t i=0;i<root->dep_count;i++){
		ldso_module*dep=root->deps[i];
		if(!dep||!dep->used)continue;
		if(!ldso_lookup_module(dep,name,symbol))continue;
		if(owner)*owner=dep;
		return 1;
	}
	return 0;
}

Elf_Addr ldso_find_sym(const char*name,ldso_module**owner){
	Elf_Sym*symbol=NULL;
	uintn_t exported=ldso_find_export(name);
	ldso_module*mod=NULL;
	Elf_Addr value=0;
	if(exported)return exported;
	ldso_lock();
	if(ldso_lookup_global(name,&mod,&symbol)){
		if(owner)*owner=mod;
		value=mod->base+(Elf_Addr)symbol->st_value;
	}
	ldso_unlock();
	return value;
}

static int lookup_for(
	ldso_module*mod,const char*name,const ldso_module*skip,
	ldso_module**owner,Elf_Sym**symbol
){
	uintn_t exported=ldso_find_export(name);
	if(exported){
		if(symbol)*symbol=NULL;
		return 0;
	}
	for(size_t i=0;i<mod->scope_count;i++){
		ldso_module*candidate=mod->scope[i];
		if(candidate==skip||!candidate||!candidate->used)continue;
		if(ldso_lookup_module(candidate,name,symbol)){
			if(owner)*owner=candidate;
			return 1;
		}
	}
	if(!mod->scope_count){
		unsigned long long after=0;
		ldso_module*candidate;
		while((candidate=ldso_global_next(&after))){
			if(candidate==skip||!candidate->used)continue;
			if(ldso_lookup_module(candidate,name,symbol)){
				if(owner)*owner=candidate;
				return 1;
			}
		}
	}
	return 0;
}

static Elf_Addr ldso_find_module_sym(
	ldso_module*mod,uint32_t sym,const char*name,bool copy
){
	ldso_module*owner=NULL;
	Elf_Sym*symbol=NULL;
	Elf_Addr value;
	if(!mod||sym>=mod->sym_count||!name)return 0;
	value=ldso_find_export(name);
	if(!value&&lookup_for(mod,name,copy?mod:NULL,&owner,&symbol))
		value=owner->base+(Elf_Addr)symbol->st_value;
	return value;
}

static int is_copy_reloc(ldso_module*mod,uint32_t type,uint32_t sym){
	if(type!=LDSO_R_COPY)return 0;
#if defined(__riscv)
	/* RISC-V assigns COPY and GLOB_DAT the same relocation number. */
	return mod->executable&&sym<mod->sym_count&&
		mod->symtab[sym].st_shndx!=SHN_UNDEF;
#else
	(void)mod;(void)sym;
	return 1;
#endif
}

static int is_tls_reloc(uint32_t type){
#if defined(__x86_64__)
	return type==R_X86_64_DTPMOD64||type==R_X86_64_DTPOFF64||
		type==R_X86_64_TPOFF64||type==R_X86_64_TLSDESC;
#elif defined(__aarch64__)
	return type==R_AARCH64_TLS_DTPMOD||type==R_AARCH64_TLS_DTPREL||
		type==R_AARCH64_TLS_TPREL||type==R_AARCH64_TLSDESC;
#elif defined(__riscv)
	return type==R_RISCV_TLS_DTPMOD32||type==R_RISCV_TLS_DTPMOD64||
		type==R_RISCV_TLS_DTPREL32||type==R_RISCV_TLS_DTPREL64||
		type==R_RISCV_TLS_TPREL32||type==R_RISCV_TLS_TPREL64||
		type==R_RISCV_TPREL_HI20||type==R_RISCV_TPREL_LO12_I||
		type==R_RISCV_TPREL_LO12_S||type==R_RISCV_TPREL_ADD;
#else
	return type==R_ARM_TLS_DTPMOD32||type==R_ARM_TLS_DTPOFF32||
		type==R_ARM_TLS_TPOFF32;
#endif
}

static int apply_rela(ldso_module*mod,Elf_Rela*rela,size_t count){
	size_t i;
	uintn_t writable_start=0,writable_end=0;
	for(i=0;i<count;i++){
		uint32_t type=ELF_R_TYPE(rela[i].r_info);
		uint32_t sym=ELF_R_SYM(rela[i].r_info);
		int copy=is_copy_reloc(mod,type,sym);
		size_t width=sizeof(Elf_Addr);
		uintn_t where_address;
		Elf_Addr*where;
		Elf_Addr value=0;
		const char*name=NULL;
#if __SIZEOF_POINTER__==8||defined(LDSO_USE_RELA)
		Elf_Addr addend=rela[i].r_addend;
#else
		Elf_Addr addend=0;
#endif
		if(is_tls_reloc(type)){
			ldso_error_set(
				LDSO_ERR_TLS,"thread-local relocation is not supported: ",
				mod->name,NULL
			);
			return -1;
		}
		if(type==0)continue;
		if(rela[i].r_offset>~(uintn_t)0-mod->base){
			ldso_error_set(
				LDSO_ERR_RELOC,"relocation address overflow in ",
				mod->name,NULL
			);
			return -1;
		}
		if(copy){
			if(!sym||sym>=mod->sym_count){
				ldso_error_set(LDSO_ERR_SYMBOL,"invalid symbol index in ",
					mod->name,NULL);
				return -1;
			}
			width=(size_t)mod->symtab[sym].st_size;
			if(!width)return -1;
		}
		where_address=mod->base+(uintn_t)rela[i].r_offset;
		if((where_address<writable_start||where_address>writable_end||
			width>writable_end-where_address)&&
			!writable_range(mod,where_address,width,
				&writable_start,&writable_end)){
			ldso_error_set(
				LDSO_ERR_RELOC,"relocation outside writable segment in ",
				mod->name,NULL
			);
			return -1;
		}
		where=(Elf_Addr*)where_address;
		if(sym){
			if(sym>=mod->sym_count||
				ldso_module_string(mod,mod->symtab[sym].st_name,&name)!=0){
				ldso_error_set(
					LDSO_ERR_SYMBOL,"invalid symbol index in ",mod->name,NULL
				);
				return -1;
			}
			if(ELF_ST_TYPE(mod->symtab[sym].st_info)==STT_TLS){
				ldso_error_set(
					LDSO_ERR_TLS,"thread-local symbol is not supported: ",
					name,NULL
				);
				return -1;
			}
			/* The relocation already named the symbol. */
			value=ldso_find_module_sym(mod,sym,name,copy);
			if(!value&&ELF_ST_BIND(mod->symtab[sym].st_info)!=STB_WEAK){
				ldso_error_set(LDSO_ERR_SYMBOL,
					"undefined symbol: ",name,NULL
				);
				return -1;
			}
		}
		if(copy){
			if(!value){
				ldso_error_set(LDSO_ERR_SYMBOL,"undefined symbol: ",name,NULL);
				return -1;
			}
			ldso_memcpy(where,(const void*)(uintptr_t)value,width);
			continue;
		}
		switch(type){
		case LDSO_R_RELATIVE:
#if defined(LDSO_USE_RELA)||__SIZEOF_POINTER__==8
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
		default:
			ldso_error_set(
				LDSO_ERR_RELOC,"unsupported relocation in ",mod->name,NULL
			);
			return -1;
		}
	}
	return 0;
}

int ldso_relocate(ldso_module*mod){
	if(!mod||mod->relocated)return 0;
	if(mod->rela&&apply_rela(mod,mod->rela,mod->rela_count)!=0)return -1;
	if(mod->jmprel&&apply_rela(mod,mod->jmprel,mod->jmprel_count)!=0)return -1;
	mod->relocated=true;
	return 0;
}

void ldso_run_init(ldso_module*mod){
	if(!mod||mod->constructed||!mod->used)return;
	mod->constructed=true;
	if(mod->init)mod->init();
	for(size_t i=0;i<mod->init_array_count;i++)
		if(mod->init_array[i])mod->init_array[i]();
}

void ldso_run_fini(ldso_module*mod){
	if(!mod||!mod->constructed||mod->destroyed)return;
	mod->destroyed=true;
	for(size_t i=mod->fini_array_count;i>0;i--)
		if(mod->fini_array[i-1])mod->fini_array[i-1]();
	if(mod->fini)mod->fini();
}
