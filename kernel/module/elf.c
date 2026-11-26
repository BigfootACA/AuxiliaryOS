/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "module"
#include"private.h"

typedef struct module_elf{
	const uint8_t*data;
	size_t size;
	const Elf64_Ehdr*header;
	const Elf64_Shdr*sections;
	const char*names;
	size_t names_size;
	size_t*offsets;
	uint64_t*symbols;
	size_t nsymbols;
	size_t plt_offset,plt_size,plt_used;
}module_elf;

static bool span(size_t size,uint64_t offset,uint64_t count){
	return offset<=size&&count<=size-offset;
}

static int module_entry_check(
	const Elf64_Shdr*section,const Elf64_Sym*symbol
){
	uint64_t minimum=1;
	if(!section||!symbol||!span(section->sh_size,symbol->st_value,symbol->st_size))
		return ENOEXEC;
#if defined(__aarch64__)
	minimum=sizeof(uint32_t);
	if(symbol->st_value&(minimum-1))return ENOEXEC;
#endif
	return span(section->sh_size,symbol->st_value,minimum)?0:ENOEXEC;
}

#ifdef CONFIG_MODULE_SELFTEST
int module_test_entry_check(const Elf64_Shdr*section,const Elf64_Sym*symbol){
	return module_entry_check(section,symbol);
}
#endif

static const char*string_at(const void*data,size_t size,size_t offset){
	const char*string=data;
	return offset<size&&memchr(string+offset,0,size-offset)?string+offset:NULL;
}

static bool module_string(module*m,const char*string){
	uintptr_t base=(uintptr_t)m->image,at=(uintptr_t)string;
	return at>=base&&at-base<m->size&&memchr(string,0,m->size-(at-base));
}

static int elf_check(module_elf*elf){
	const Elf64_Ehdr*h;
	const Elf64_Shdr*names;
	if(elf->size<sizeof(*h))return ENOEXEC;
	h=elf->header=(const void*)elf->data;
	if(memcmp(h->e_ident,ELFMAG,SELFMAG)||h->e_ident[EI_CLASS]!=ELFCLASS64||
		h->e_ident[EI_DATA]!=ELFDATA2LSB||h->e_ident[EI_VERSION]!=EV_CURRENT||
		h->e_version!=EV_CURRENT||h->e_type!=ET_REL||h->e_ehsize!=sizeof(*h)||
		h->e_shentsize!=sizeof(Elf64_Shdr)||!h->e_shnum||h->e_shnum>4096||
		(h->e_shoff&7)||!span(elf->size,h->e_shoff,(uint64_t)h->e_shnum*sizeof(Elf64_Shdr))||
		h->e_shstrndx>=h->e_shnum)return ENOEXEC;
#if defined(__riscv__)
	if(h->e_machine!=EM_RISCV)return ENOEXEC;
#elif defined(__aarch64__)
	if(h->e_machine!=EM_AARCH64)return ENOEXEC;
#elif defined(__x86_64__)
	if(h->e_machine!=EM_X86_64)return ENOEXEC;
#else
	return ENOTSUP;
#endif
	elf->sections=(const void*)(elf->data+h->e_shoff);
	names=&elf->sections[h->e_shstrndx];
	if(names->sh_type!=SHT_STRTAB||!span(elf->size,names->sh_offset,names->sh_size))return ENOEXEC;
	elf->names=(const void*)(elf->data+names->sh_offset);
	elf->names_size=names->sh_size;
	for(size_t i=0;i<h->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		if(!string_at(elf->names,elf->names_size,s->sh_name))return ENOEXEC;
		if(s->sh_type!=SHT_NOBITS&&!span(elf->size,s->sh_offset,s->sh_size))return ENOEXEC;
		if(s->sh_flags&(SHF_TLS|SHF_COMPRESSED))return ENOTSUP;
		if((s->sh_flags&(SHF_WRITE|SHF_EXECINSTR))==(SHF_WRITE|SHF_EXECINSTR))return ENOEXEC;
		if(s->sh_addralign&&(s->sh_addralign&(s->sh_addralign-1)))return ENOEXEC;
		if(s->sh_addralign>PAGE_SIZE)return ENOTSUP;
	}
	return 0;
}

static int elf_allocate(module*m,module_elf*elf){
	size_t total=0;
	elf->offsets=malloc(elf->header->e_shnum*sizeof(size_t));
	if(!elf->offsets)return ENOMEM;
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		elf->offsets[i]=SIZE_MAX;
		if(!(s->sh_flags&SHF_ALLOC)||!s->sh_size)continue;
		if(s->sh_type!=SHT_PROGBITS&&s->sh_type!=SHT_NOBITS)return ENOTSUP;
		if(s->sh_size>MODULE_MAX_SIZE-total)return E2BIG;
		elf->offsets[i]=total;
		total=round_up(total+s->sh_size,PAGE_SIZE);
		if(total>MODULE_MAX_SIZE)return E2BIG;
	}
	elf->plt_offset=total;
	if(elf->header->e_machine==EM_AARCH64)for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		if(s->sh_type!=SHT_RELA)continue;
		if(s->sh_info>=elf->header->e_shnum)return ENOEXEC;
		if(elf->offsets[s->sh_info]==SIZE_MAX)continue;
		if(s->sh_entsize!=sizeof(Elf64_Rela)||s->sh_size%sizeof(Elf64_Rela)||(s->sh_offset&7))return ENOEXEC;
		const Elf64_Rela*relocs=(const void*)(elf->data+s->sh_offset);
		for(size_t j=0;j<s->sh_size/sizeof(*relocs);j++){
			unsigned type=ELF64_R_TYPE(relocs[j].r_info);
			if(type==R_AARCH64_CALL26||type==R_AARCH64_JUMP26)elf->plt_size+=16;
		}
	}
	elf->plt_size=round_up(elf->plt_size,PAGE_SIZE);
	if(elf->plt_size>MODULE_MAX_SIZE-total)return E2BIG;
	total+=elf->plt_size;
	if(!total)return ENOEXEC;
	m->size=total,m->npages=total/PAGE_SIZE;
	if(!(m->pages=zalloc(m->npages*sizeof(page*))))return ENOMEM;
	if(!(m->linear_ro=zalloc(m->npages*sizeof(bool))))return ENOMEM;
	for(size_t i=0;i<m->npages;i++){
		if(!(m->pages[i]=alloc_page()))return ENOMEM;
		memset(page_to_virt(m->pages[i]),0,PAGE_SIZE);
	}
	if(!(m->image=vmap_pages(m->pages,m->npages,(memory_map_flags){.num=MEM_FLAG_RW})))return ENOMEM;
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		if(elf->offsets[i]==SIZE_MAX||s->sh_type==SHT_NOBITS)continue;
		memcpy((uint8_t*)m->image+elf->offsets[i],elf->data+s->sh_offset,s->sh_size);
	}
	return 0;
}

static int elf_symbols(module*m,module_elf*elf){
	const Elf64_Shdr*table=NULL,*strings;
	int r;
	for(size_t i=0;i<elf->header->e_shnum;i++)if(elf->sections[i].sh_type==SHT_SYMTAB){
		if(table)return ENOEXEC;
		table=&elf->sections[i];
	}
	if(!table||table->sh_entsize!=sizeof(Elf64_Sym)||table->sh_size%sizeof(Elf64_Sym)||
		(table->sh_offset&7)||table->sh_link>=elf->header->e_shnum)return ENOEXEC;
	strings=&elf->sections[table->sh_link];
	if(strings->sh_type!=SHT_STRTAB)return ENOEXEC;
	elf->nsymbols=table->sh_size/sizeof(Elf64_Sym);
	if(!elf->nsymbols)return ENOEXEC;
	if(!(elf->symbols=zalloc(elf->nsymbols*sizeof(uint64_t))))return ENOMEM;
	const Elf64_Sym*symbols=(const void*)(elf->data+table->sh_offset);
	for(size_t i=1;i<elf->nsymbols;i++){
		const Elf64_Sym*s=&symbols[i];
		const char*name=string_at(elf->data+strings->sh_offset,strings->sh_size,s->st_name);
		if(!name)return ENOEXEC;
		if(s->st_shndx==SHN_UNDEF){
			if((r=module_resolve(m,name,ELF64_ST_BIND(s->st_info)==STB_WEAK,&elf->symbols[i])))return r;
		}else if(s->st_shndx==SHN_ABS)elf->symbols[i]=s->st_value;
		else{
			if(s->st_shndx>=elf->header->e_shnum)return ENOEXEC;
			const Elf64_Shdr*section=&elf->sections[s->st_shndx];
			if(!span(section->sh_size,s->st_value,s->st_size))return ENOEXEC;
			if(elf->offsets[s->st_shndx]==SIZE_MAX){elf->symbols[i]=UINT64_MAX;continue;}
			elf->symbols[i]=(uintptr_t)m->image+elf->offsets[s->st_shndx]+s->st_value;
			if(!strcmp(name,"init_module")||!strcmp(name,"cleanup_module")){
				if(!(section->sh_flags&SHF_EXECINSTR)||ELF64_ST_TYPE(s->st_info)!=STT_FUNC)return ENOEXEC;
				if(module_entry_check(section,s))return ENOEXEC;
				if(!strcmp(name,"init_module"))m->init=(void*)(uintptr_t)elf->symbols[i];
				else m->exit=(void*)(uintptr_t)elf->symbols[i];
			}
		}
	}
	return m->init?0:ENOEXEC;
}

static int elf_relocate(module*m,module_elf*elf){
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i],*target;
		if(s->sh_type!=SHT_RELA&&s->sh_type!=SHT_REL)continue;
		if(s->sh_info>=elf->header->e_shnum)return ENOEXEC;
		if(elf->offsets[s->sh_info]==SIZE_MAX)continue;
		if(s->sh_type!=SHT_RELA)return ENOTSUP;
		if(s->sh_entsize!=sizeof(Elf64_Rela)||s->sh_size%sizeof(Elf64_Rela)||
			(s->sh_offset&7)||s->sh_link>=elf->header->e_shnum||elf->sections[s->sh_link].sh_type!=SHT_SYMTAB)return ENOEXEC;
		target=&elf->sections[s->sh_info];
		const Elf64_Rela*relocs=(const void*)(elf->data+s->sh_offset);
		for(size_t j=0;j<s->sh_size/sizeof(*relocs);j++){
			const Elf64_Rela*rel=&relocs[j];
			unsigned type=ELF64_R_TYPE(rel->r_info);
			size_t symbol=ELF64_R_SYM(rel->r_info),width=module_reloc_size(elf->header->e_machine,type);
			if(width==SIZE_MAX)return ENOTSUP;
			if(symbol>=elf->nsymbols||!span(target->sh_size,rel->r_offset,width))return ENOEXEC;
			if(width&&elf->symbols[symbol]==UINT64_MAX)return ENOEXEC;
			void*place=(uint8_t*)m->image+elf->offsets[s->sh_info]+rel->r_offset;
			int r=module_reloc_apply(elf->header->e_machine,type,place,elf->symbols[symbol],rel->r_addend,(uintptr_t)place);
			if(r==ERANGE&&elf->header->e_machine==EM_AARCH64&&(type==R_AARCH64_CALL26||type==R_AARCH64_JUMP26)){
				uint64_t destination=elf->symbols[symbol]+rel->r_addend;
				if((destination&3)||elf->plt_size-elf->plt_used<16)return ERANGE;
				uint8_t*entry=(uint8_t*)m->image+elf->plt_offset+elf->plt_used;
				const uint32_t code[]={0x58000050,0xd61f0200};
				memcpy(entry,code,8);
				memcpy(entry+8,&destination,8);
				elf->plt_used+=16;
				r=module_reloc_apply(EM_AARCH64,type,place,(uintptr_t)entry,0,(uintptr_t)place);
			}
			if(r){
				log_warn("%s: relocation %u in %s at %zu: %s",m->name,type,elf->names+target->sh_name,(size_t)rel->r_offset,strerror(r));
				return r;
			}
		}
	}
	return 0;
}

static int elf_parameters(module*m,module_elf*elf){
	const module_parameter*parameters=NULL;
	size_t count=0;
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		const char*name=elf->names+s->sh_name;
		if(strcmp(name,".module.params"))continue;
		if(elf->offsets[i]==SIZE_MAX||s->sh_size%sizeof(*parameters))return ENOEXEC;
		parameters=(const void*)((uint8_t*)m->image+elf->offsets[i]);
		count=s->sh_size/sizeof(*parameters);
	}
	char*cursor=m->args,*token;
	while((token=strsep(&cursor," \t"))){
		if(!*token)continue;
		char*value=strchr(token,'=');
		if(!value)return EINVAL;
		*value++=0;
		const module_parameter*p=NULL;
		for(size_t i=0;i<count;i++){
			if(!module_string(m,parameters[i].name))return ENOEXEC;
			if(!strcmp(parameters[i].name,token)){p=&parameters[i];break;}
		}
		if(!p)return EINVAL;
		size_t width=p->type==MODULE_PARAM_charp?sizeof(char*):p->type==MODULE_PARAM_bool?sizeof(bool):sizeof(int);
		size_t align=p->type==MODULE_PARAM_charp?_Alignof(char*):p->type==MODULE_PARAM_bool?_Alignof(bool):_Alignof(int);
		uintptr_t at=(uintptr_t)p->value,base=(uintptr_t)m->image;
		if(at<base||!span(m->size,at-base,width))return ENOEXEC;
		if(at%align)return EINVAL;
		bool writable=false;
		for(size_t i=0;i<elf->header->e_shnum;i++)if(elf->offsets[i]!=SIZE_MAX&&
			(elf->sections[i].sh_flags&SHF_WRITE)&&at-base>=elf->offsets[i]&&
			span(elf->sections[i].sh_size,at-base-elf->offsets[i],width))writable=true;
		if(!writable)return ENOEXEC;
		if(p->type==MODULE_PARAM_charp){*(char**)p->value=value;continue;}
		if(p->type==MODULE_PARAM_bool){
			if(!strcmp(value,"1")||!strcmp(value,"y")||!strcmp(value,"true"))*(bool*)p->value=true;
			else if(!strcmp(value,"0")||!strcmp(value,"n")||!strcmp(value,"false"))*(bool*)p->value=false;
			else return EINVAL;
			continue;
		}
		char*end;
		errno=0;
		if(p->type==MODULE_PARAM_int){
			long number=strtol(value,&end,0);
			if(!*value||end==value||*end)return EINVAL;
			if(errno==ERANGE||number<INT_MIN||number>INT_MAX)return ERANGE;
			*(int*)p->value=number;
		}else if(p->type==MODULE_PARAM_uint){
			unsigned long number=strtoul(value,&end,0);
			if(!*value||*value=='-'||end==value||*end)return EINVAL;
			if(errno==ERANGE||number>UINT_MAX)return ERANGE;
			*(unsigned*)p->value=number;
		}else return ENOTSUP;
	}
	return 0;
}

static int protect_page(module*m,size_t offset,unsigned flags){
	uintn_t physical=page_to_phys(m->pages[offset/PAGE_SIZE]);
	uintn_t linear=(uintn_t)page_to_virt(m->pages[offset/PAGE_SIZE]);
	int r;
	if(!(flags&MEM_FLAG_WRITABLE)){
		if((r=mm_map_virt_to_phy(linear,physical,PAGE_SIZE,MEM_HEAP,
			(memory_map_flags){.num=MEM_FLAG_RO})))return r;
		m->linear_ro[offset/PAGE_SIZE]=true;
	}
	return mm_map_virt_to_phy((uintptr_t)m->image+offset,physical,PAGE_SIZE,MEM_KERNEL,(memory_map_flags){.num=flags});
}

static int elf_protect(module*m,module_elf*elf){
	cache_wb_data(m->image,m->size);
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		if(elf->offsets[i]==SIZE_MAX)continue;
		unsigned flags=(s->sh_flags&SHF_WRITE)?MEM_FLAG_RW:(s->sh_flags&SHF_EXECINSTR)?MEM_FLAG_ROX:MEM_FLAG_RO;
		const char*name=elf->names+s->sh_name;
		if(!strcmp(name,".module.exports")||!strcmp(name,".module.params")||!strcmp(name,".modinfo"))flags=MEM_FLAG_RO;
		for(size_t offset=elf->offsets[i];offset<elf->offsets[i]+s->sh_size;offset+=PAGE_SIZE){
			int r=protect_page(m,offset,flags);
			if(r)return r;
		}
	}
	for(size_t offset=elf->plt_offset;offset<elf->plt_offset+elf->plt_size;offset+=PAGE_SIZE){
		int r=protect_page(m,offset,MEM_FLAG_ROX);
		if(r)return r;
	}
	cache_inv_ins(m->image,m->size);
	return 0;
}

static int elf_metadata(module*m,module_elf*elf,unsigned depth){
	bool license_seen=false,vermagic_seen=false;
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		if(strcmp(elf->names+s->sh_name,".modinfo"))continue;
		if(s->sh_type!=SHT_PROGBITS)return ENOEXEC;
		const char*at=(const void*)(elf->data+s->sh_offset);
		size_t left=s->sh_size;
		while(left){
			const char*end=memchr(at,0,left);
			if(!end)return ENOEXEC;
			if(!license_seen&&!strncmp(at,"license=",8)){
				static const char*const compatible[]={"GPL","GPL v2","GPL and additional rights",
					"Dual BSD/GPL","Dual MIT/GPL","Dual MPL/GPL","LGPL"};
				license_seen=true;
				for(size_t j=0;j<ARRAY_SIZE(compatible);j++)if(!strcmp(at+8,compatible[j]))m->gpl=true;
			}
			if(!strncmp(at,"vermagic=",9)){
				if(vermagic_seen||strlen(at+9)>=sizeof(m->vermagic)||strcmp(at+9,MODULE_VERMAGIC))return ENOEXEC;
				strcpy(m->vermagic,at+9),vermagic_seen=true;
			}
			left-=(size_t)(end-at)+1,at=end+1;
		}
	}
	if(!vermagic_seen)return ENOEXEC;
	for(size_t i=0;i<elf->header->e_shnum;i++){
		const Elf64_Shdr*s=&elf->sections[i];
		if(strcmp(elf->names+s->sh_name,".modinfo"))continue;
		if(s->sh_type!=SHT_PROGBITS)return ENOEXEC;
		const char*at=(const void*)(elf->data+s->sh_offset);
		size_t left=s->sh_size;
		while(left){
			const char*end=memchr(at,0,left);
			if(!end)return ENOEXEC;
			if(!strncmp(at,"depends=",8)&&at[8]){
				const char*cursor=at+8;
				while(cursor<end){
					const char*comma=memchr(cursor,',',(size_t)(end-cursor));
					size_t length=comma?(size_t)(comma-cursor):(size_t)(end-cursor);
					char name[MODULE_MAX_DEP_NAME];
					if(!length||length>=sizeof(name))return EINVAL;
					memcpy(name,cursor,length),name[length]=0;
					int r=module_pin_dependency(m,name,depth+1);
					if(r)return r;
					if(!comma)break;
					cursor=comma+1;
				}
			}
			left-=(size_t)(end-at)+1,at=end+1;
		}
	}
	return 0;
}

int module_prepare(module*m,const void*image,size_t size,unsigned depth){
	module_elf elf={.data=image,.size=size};
	int r=elf_check(&elf);
	if(r)goto done;
	if((r=elf_metadata(m,&elf,depth))||(r=elf_allocate(m,&elf))||
		(r=elf_symbols(m,&elf))||(r=elf_relocate(m,&elf))||
		(r=elf_parameters(m,&elf)))goto done;
	for(size_t i=0;i<elf.header->e_shnum;i++)if(!strcmp(elf.names+elf.sections[i].sh_name,".module.exports")){
		if(elf.offsets[i]==SIZE_MAX||elf.sections[i].sh_size%sizeof(module_symbol)){r=ENOEXEC;goto done;}
		m->exports=(const void*)((uint8_t*)m->image+elf.offsets[i]);
		m->nexports=elf.sections[i].sh_size/sizeof(module_symbol);
		for(size_t j=0;j<m->nexports;j++){
			if(!module_string(m,m->exports[j].name)){r=ENOEXEC;goto done;}
			uintptr_t at=(uintptr_t)m->exports[j].address;
			if(at<(uintptr_t)m->image||at-(uintptr_t)m->image>=m->size){r=ENOEXEC;goto done;}
		}
	}
	for(size_t i=0;i<elf.header->e_shnum;i++)if(!strcmp(elf.names+elf.sections[i].sh_name,".dyndbg")){
		const Elf64_Shdr *section=&elf.sections[i];
		if(elf.offsets[i]==SIZE_MAX||section->sh_size%sizeof(dyndbg_site)){
			r=ENOEXEC;goto done;
		}
		m->dyndbg_start=(dyndbg_site *)((uint8_t *)m->image+elf.offsets[i]);
		m->dyndbg_count=section->sh_size/sizeof(dyndbg_site);
	}
	r=elf_protect(m,&elf);
done:
	free(elf.offsets);
	free(elf.symbols);
	return r;
}

#ifdef CONFIG_MODULE_SELFTEST
bool module_test_fail_memory_free;
#endif

int module_memory_free(module*m){
	int r,ret=0;
#ifdef CONFIG_MODULE_SELFTEST
	if(module_test_fail_memory_free){
		module_test_fail_memory_free=false;
		return ENOMEM;
	}
#endif
	if(m->image&&(r=vfree_checked(m->image))){
		log_error("module %s: retaining pages after alias release failed",m->name);
		return r;
	}
	m->image=NULL;
	for(size_t i=0;i<m->npages;i++)if(m->pages&&m->pages[i]){
		if(m->linear_ro[i]&&(r=mm_map_virt_to_phy((uintn_t)page_to_virt(m->pages[i]),
			page_to_phys(m->pages[i]),PAGE_SIZE,MEM_HEAP,(memory_map_flags){.num=MEM_FLAG_RW}))){
			log_error("module %s: retaining page after permission restore failed",m->name);
			ret=r;
			continue;
		}
		free_page(m->pages[i]);
		m->pages[i]=NULL;
	}
	if(ret)return ret;
	free(m->pages);
	m->pages=NULL;
	free(m->linear_ro);
	m->linear_ro=NULL;
	return 0;
}
