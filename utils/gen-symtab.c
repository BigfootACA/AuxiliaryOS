// SPDX-License-Identifier: LGPL-3.0-or-later

#define HAVE_uint8_t
#define HAVE_uint16_t
#define HAVE_uint32_t
#define HAVE_uint64_t
#include<err.h>
#include<gelf.h>
#include<fcntl.h>
#include<stdio.h>
#include<unistd.h>
#include<string.h>
#include<stdint.h>
#include<stdlib.h>
#include<elf.h>
#include<defines.h>
#include<libelf.h>
#include<stdbool.h>
#include<sys/stat.h>
#include"kernel/core/debugging.h"
#include"stdc/crc.h"

int main(int argc,char**argv){
	if(argc!=3){
		fprintf(stderr,"Usage: gen-symtab <INPUT> <OUTPUT>\n");
		fprintf(stderr,"  INPUT: ELF file input\n");
		fprintf(stderr,"  INPUT: PE/COFF section binary output\n");
		return 1;
	}
	elf_version(EV_CURRENT);
	int ifd=open(argv[1],O_CLOEXEC|O_RDONLY);
	if(ifd<0)err(1,"open input file %s failed",argv[1]);
	int ofd=open(argv[2],O_CLOEXEC|O_WRONLY|O_CREAT|O_TRUNC,0644);
	if(ofd<0)err(1,"open output file %s failed",argv[2]);
	Elf*elf=elf_begin(ifd,ELF_C_READ,NULL);
	if(!elf)errx(1,"read input file %s failed",argv[1]);
	GElf_Shdr shdr,symtab_shdr;
	size_t shstrndx;
	bool found_symbols = false;
	Elf_Scn*symtab_scn=NULL;
	if(elf_getshdrstrndx(elf,&shstrndx)!=0)
		errx(1,"find section name table failed");
	Elf_Scn*scn=NULL;
	while((scn=elf_nextscn(elf,scn))){
		if(!gelf_getshdr(scn,&shdr))continue;
		if(shdr.sh_type==SHT_SYMTAB&&!symtab_scn){
			symtab_scn=scn;
			symtab_shdr=shdr;
		}
		const char*section=elf_strptr(elf,shstrndx,shdr.sh_name);
		if (section && strcmp(section, ".symbols") == 0)
			found_symbols = true;
	}
	if(!symtab_scn)errx(1,"find symtab failed");
	if (!found_symbols)
		errx(1, "find .symbols section failed");
	Elf_Data*data=elf_getdata(symtab_scn,NULL);
	if(!data)errx(1,"no symbol failed");
	char*name;
	GElf_Sym sym;
	size_t count=0;
	size_t str_size=0;
	Elf64_Xword input_count=symtab_shdr.sh_size/symtab_shdr.sh_entsize;
	for(Elf64_Xword i=0;i<input_count;i++){
		if(!gelf_getsym(data,i,&sym))continue;
		name=elf_strptr(elf,symtab_shdr.sh_link,sym.st_name);
		if(
			!name||!name[0]||name[0]=='$'||sym.st_shndx==SHN_UNDEF||
			(ELF64_ST_TYPE(sym.st_info)!=STT_FUNC&&
			 ELF64_ST_TYPE(sym.st_info)!=STT_OBJECT)
		)continue;
		count++;
		str_size+=strlen(name)+1;
	}
	size_t table=sizeof(ksym_head)+(sizeof(ksym)*count);
	size_t size=table+sizeof(uint64_t)+str_size;
	if (size > UINT32_MAX)
		errx(1, "symbol table too large: %zu", size);
	void *body = malloc(size);
	if(!body)errx(1,"allocate symtab failed");
	memset(body, 0, size);
	ksym_head*head=body;
	memcpy(head->magic,"KSYM",sizeof(head->magic));
	head->str_off=table;
	head->count=count;
	char*str_end=body+size;
	char*str_start=body+table;
	char*str_off=str_start+sizeof(uint64_t);
	size_t index=0;
	for(Elf64_Xword i=0;i<input_count;i++){
		if(!gelf_getsym(data,i,&sym))continue;
		name=elf_strptr(elf,symtab_shdr.sh_link,sym.st_name);
		if(
			!name||!name[0]||name[0]=='$'||sym.st_shndx==SHN_UNDEF||
			(ELF64_ST_TYPE(sym.st_info)!=STT_FUNC&&
			 ELF64_ST_TYPE(sym.st_info)!=STT_OBJECT)
		)continue;
		ksym*ksym=&head->symbols[index++];
		ksym->type=ELF64_ST_TYPE(sym.st_info);
		ksym->bind=ELF64_ST_BIND(sym.st_info);
		ksym->addr=sym.st_value;
		ksym->size=sym.st_size;
		if(str_end>str_off){
			size_t len=strlen(name);
			size_t remain=(str_end-str_off);
			size_t got=MIN(remain-1,len+1);
			memcpy(str_off,name,got);
			ksym->name=(str_off-str_start);
			str_off+=got;
		}
	}
	head->crc32 = crc32(body, size);
	if (write(ofd, body, size) != (ssize_t)size)
		errx(1, "write symbol table failed");
	free(body);
	elf_end(elf);
	close(ifd);
	close(ofd);
	return 0;
}
