#include<defines.h>
#include<errno.h>
#include<endian.h>
#include<elf.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include"coredump.h"

#define REMOTEPROC_DUMP_LIMIT (256U*1024U*1024U)

static void*dump_allocate(size_t size,void*private){
	(void)private;
	return malloc(size);
}

static void dump_release(void*data,void*private){
	(void)private;
	free(data);
}

static void dump_snapshot_release(struct kref*refs){
	remoteproc_dump_snapshot*snapshot=container_of(refs,remoteproc_dump_snapshot,refs);
	snapshot->allocator.release(snapshot->data,snapshot->allocator.private);
	free(snapshot);
}

void remoteproc_dump_put(remoteproc_dump_snapshot*snapshot){
	if(snapshot)kref_put(&snapshot->refs,dump_snapshot_release);
}

remoteproc_dump_snapshot*remoteproc_dump_get(remoteproc*rproc){
	remoteproc_dump_snapshot*snapshot;
	uintn_t flags;
	if(!rproc)EPRET(EINVAL);
	flags=spinlock_lock_irqsave(&rproc->dump_lock);
	snapshot=rproc->dump_snapshot;
	if(snapshot)kref_get(&snapshot->refs);
	spinlock_unlock_irqrestore(&rproc->dump_lock,flags);
	if(!snapshot)SETERR(ENOENT);
	return snapshot;
}

size_t remoteproc_dump_size(const remoteproc_dump_snapshot*snapshot){
	return snapshot?snapshot->size:0;
}

int remoteproc_dump_read(
	const remoteproc_dump_snapshot*snapshot,uint64_t offset,void*out,size_t size,size_t*done
){
	if(!snapshot||!done||(!out&&size))return EINVAL;
	*done=0;
	if(offset>=snapshot->size)return 0;
	*done=MIN(size,snapshot->size-(size_t)offset);
	if(*done)memcpy(out,(const uint8_t*)snapshot->data+(size_t)offset,*done);
	return 0;
}

void remoteproc_coredump_clear_segments(remoteproc*rproc){
	remoteproc_dump_segment*segment;
	if(!rproc)return;
	while((segment=rproc->dump_segments)){
		rproc->dump_segments=segment->next;
		free(segment);
	}
}

void remoteproc_coredump_cleanup(remoteproc*rproc){
	remoteproc_dump_snapshot*snapshot;
	uintn_t flags;
	if(!rproc)return;
	remoteproc_coredump_clear_segments(rproc);
	flags=spinlock_lock_irqsave(&rproc->dump_lock);
	snapshot=rproc->dump_snapshot,rproc->dump_snapshot=NULL;
	spinlock_unlock_irqrestore(&rproc->dump_lock,flags);
	remoteproc_dump_put(snapshot);
}

int remoteproc_coredump_set_elf_info(
	remoteproc*rproc,unsigned elf_class,uint16_t machine,uint64_t entry,bool sections
){
	if(!rproc||(elf_class!=ELFCLASS32&&elf_class!=ELFCLASS64))return EINVAL;
	if(elf_class==ELFCLASS32&&entry>UINT32_MAX)return EOVERFLOW;
	rproc->dump_elf_class=elf_class,rproc->dump_machine=machine;
	rproc->dump_entry=entry,rproc->dump_sections=sections;
	return 0;
}

int remoteproc_coredump_add_custom_segment(
	remoteproc*rproc,uint64_t address,size_t size,const char*name,
	remoteproc_dump_reader read,void*private
){
	remoteproc_dump_segment*segment,**at;
	if(!rproc||!rproc->ops||!size||(!read&&!rproc->ops->dump_read))return EINVAL;
	if(address>UINT64_MAX-(size-1U))return EOVERFLOW;
	if(name&&strnlen(name,sizeof(segment->name))>=sizeof(segment->name))return ENAMETOOLONG;
	if(!(segment=zalloc(sizeof(*segment))))return ENOMEM;
	segment->address=address,segment->size=size;
	segment->read=read,segment->private=private;
	strlcpy(segment->name,name?:"memory",sizeof(segment->name));
	for(at=&rproc->dump_segments;*at;at=&(*at)->next){}
	*at=segment;
	return 0;
}

int remoteproc_coredump_add_segment(remoteproc*rproc,uint64_t address,size_t size){
	return remoteproc_coredump_add_custom_segment(rproc,address,size,NULL,NULL,NULL);
}

typedef struct dump_layout{
	size_t count,header,entry,strings,table,payload,total;
	bool elf64,sections;
}dump_layout;

static int dump_add_size(size_t*total,size_t amount){
	if(*total>SIZE_MAX-amount)return EOVERFLOW;
	*total+=amount;
	return 0;
}

static int dump_get_layout(remoteproc*rproc,dump_layout*layout){
	int result;
	if(!rproc->dump_segments)return ENOENT;
	if(rproc->dump_elf_class!=ELFCLASS32&&rproc->dump_elf_class!=ELFCLASS64)return EINVAL;
	layout->elf64=rproc->dump_elf_class==ELFCLASS64;
	layout->sections=rproc->dump_sections;
	layout->header=layout->elf64?sizeof(Elf64_Ehdr):sizeof(Elf32_Ehdr);
	layout->entry=layout->sections?
		(layout->elf64?sizeof(Elf64_Shdr):sizeof(Elf32_Shdr)):
		(layout->elf64?sizeof(Elf64_Phdr):sizeof(Elf32_Phdr));
	layout->strings=layout->sections?sizeof("STR_TBL")+1U:0;
	for(remoteproc_dump_segment*segment=rproc->dump_segments;segment;segment=segment->next){
		if(!layout->elf64&&(segment->address>UINT32_MAX||
		   segment->size-1U>UINT32_MAX-segment->address))return EOVERFLOW;
		if(layout->sections&&(result=dump_add_size(&layout->strings,strlen(segment->name)+1U)))
			return result;
		if((result=dump_add_size(&layout->total,segment->size)))return result;
		layout->count++;
		if(layout->count>=(layout->sections?SHN_LORESERVE-2U:PN_XNUM))return EOVERFLOW;
	}
	layout->table=layout->entry*(layout->count+(layout->sections?2U:0U));
	layout->payload=layout->header;
	if((result=dump_add_size(&layout->payload,layout->table))||
	   (result=dump_add_size(&layout->payload,layout->strings))||
	   (result=dump_add_size(&layout->total,layout->payload)))return result;
	if(!layout->elf64&&layout->total>UINT32_MAX)return EOVERFLOW;
	if(layout->total>(rproc->dump_limit?:REMOTEPROC_DUMP_LIMIT))return EFBIG;
	return 0;
}

static void dump_header(remoteproc*rproc,const dump_layout*layout,void*data){
	uint8_t*ident=data;
	memcpy(ident,ELFMAG,SELFMAG);
	ident[EI_CLASS]=rproc->dump_elf_class;
	ident[EI_DATA]=ELFDATA2LSB,ident[EI_VERSION]=EV_CURRENT;
	if(layout->elf64){
		Elf64_Ehdr*header=data;
		header->e_type=htole16(ET_CORE),header->e_machine=htole16(rproc->dump_machine);
		header->e_version=htole32(EV_CURRENT),header->e_entry=htole64(rproc->dump_entry);
		header->e_ehsize=htole16(sizeof(*header));
		if(layout->sections){
			header->e_shoff=htole64(layout->header),header->e_shentsize=htole16(layout->entry);
			header->e_shnum=htole16(layout->count+2U),header->e_shstrndx=htole16(1);
		}else{
			header->e_phoff=htole64(layout->header),header->e_phentsize=htole16(layout->entry);
			header->e_phnum=htole16(layout->count);
		}
	}else{
		Elf32_Ehdr*header=data;
		header->e_type=htole16(ET_CORE),header->e_machine=htole16(rproc->dump_machine);
		header->e_version=htole32(EV_CURRENT),header->e_entry=htole32(rproc->dump_entry);
		header->e_ehsize=htole16(sizeof(*header));
		if(layout->sections){
			header->e_shoff=htole32(layout->header),header->e_shentsize=htole16(layout->entry);
			header->e_shnum=htole16(layout->count+2U),header->e_shstrndx=htole16(1);
		}else{
			header->e_phoff=htole32(layout->header),header->e_phentsize=htole16(layout->entry);
			header->e_phnum=htole16(layout->count);
		}
	}
}

static void dump_program(
	const dump_layout*layout,void*data,size_t index,size_t offset,remoteproc_dump_segment*segment
){
	void*entry=(uint8_t*)data+layout->header+index*layout->entry;
	if(layout->elf64){
		Elf64_Phdr*header=entry;
		header->p_type=htole32(PT_LOAD),header->p_flags=htole32(PF_R|PF_W|PF_X);
		header->p_offset=htole64(offset),header->p_vaddr=htole64(segment->address);
		header->p_paddr=header->p_vaddr;
		header->p_filesz=htole64(segment->size),header->p_memsz=header->p_filesz;
	}else{
		Elf32_Phdr*header=entry;
		header->p_type=htole32(PT_LOAD),header->p_flags=htole32(PF_R|PF_W|PF_X);
		header->p_offset=htole32(offset),header->p_vaddr=htole32(segment->address);
		header->p_paddr=header->p_vaddr;
		header->p_filesz=htole32(segment->size),header->p_memsz=header->p_filesz;
	}
}

static void dump_section(
	const dump_layout*layout,void*data,size_t index,size_t offset,size_t name,
	remoteproc_dump_segment*segment
){
	void*entry=(uint8_t*)data+layout->header+index*layout->entry;
	uint32_t type=segment?SHT_PROGBITS:SHT_STRTAB;
	size_t size=segment?segment->size:layout->strings;
	uint64_t address=segment?segment->address:0;
	if(layout->elf64){
		Elf64_Shdr*header=entry;
		header->sh_name=htole32(name),header->sh_type=htole32(type);
		header->sh_offset=htole64(offset),header->sh_size=htole64(size);
		header->sh_addr=htole64(address),header->sh_flags=htole64(segment?SHF_WRITE:0);
	}else{
		Elf32_Shdr*header=entry;
		header->sh_name=htole32(name),header->sh_type=htole32(type);
		header->sh_offset=htole32(offset),header->sh_size=htole32(size);
		header->sh_addr=htole32(address),header->sh_flags=htole32(segment?SHF_WRITE:0);
	}
}

int remoteproc_coredump_capture_with_allocator(
	remoteproc*rproc,const remoteproc_dump_allocator*allocator
){
	remoteproc_dump_snapshot*snapshot,*previous;
	dump_layout layout={0};
	size_t offset,index=0,name=sizeof("STR_TBL")+1U;
	uint8_t*strings=NULL;
	uintn_t flags;
	int result;
	if(!rproc)return EINVAL;
	if(allocator&&(!allocator->allocate||!allocator->release))return EINVAL;
	if((result=dump_get_layout(rproc,&layout)))return result;
	if(!(snapshot=zalloc(sizeof(*snapshot))))return ENOMEM;
	snapshot->allocator=allocator?*allocator:(remoteproc_dump_allocator){
		.allocate=dump_allocate,.release=dump_release,
	};
	if(!(snapshot->data=snapshot->allocator.allocate(layout.total,snapshot->allocator.private))){
		free(snapshot);
		return ENOMEM;
	}
	kref_init(&snapshot->refs);
	snapshot->size=layout.total;
	flags=spinlock_lock_irqsave(&rproc->state_lock);
	snapshot->crash_count=rproc->crash_count;
	spinlock_unlock_irqrestore(&rproc->state_lock,flags);
	memzero(snapshot->data,layout.total);
	dump_header(rproc,&layout,snapshot->data);
	if(layout.sections){
		strings=(uint8_t*)snapshot->data+layout.header+layout.table;
		memcpy(strings+1,"STR_TBL",sizeof("STR_TBL"));
		dump_section(&layout,snapshot->data,1,layout.header+layout.table,1,NULL);
	}
	offset=layout.payload;
	for(remoteproc_dump_segment*segment=rproc->dump_segments;segment;segment=segment->next,index++){
		if(layout.sections){
			memcpy(strings+name,segment->name,strlen(segment->name)+1U);
			dump_section(&layout,snapshot->data,index+2U,offset,name,segment);
			name+=strlen(segment->name)+1U;
		}else dump_program(&layout,snapshot->data,index,offset,segment);
		if(segment->read)result=segment->read(rproc,segment->address,0,
			(uint8_t*)snapshot->data+offset,segment->size,segment->private);
		else result=rproc->ops->dump_read(rproc,segment->address,
			(uint8_t*)snapshot->data+offset,segment->size);
		if(result){remoteproc_dump_put(snapshot);return result;}
		offset+=segment->size;
	}
	flags=spinlock_lock_irqsave(&rproc->dump_lock);
	previous=rproc->dump_snapshot,rproc->dump_snapshot=snapshot;
	spinlock_unlock_irqrestore(&rproc->dump_lock,flags);
	remoteproc_dump_put(previous);
	return 0;
}

int remoteproc_coredump_capture(remoteproc*rproc){
	return remoteproc_coredump_capture_with_allocator(rproc,NULL);
}
