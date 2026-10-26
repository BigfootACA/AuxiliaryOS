/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<elf.h>
#include<gelf.h>
#include<libelf.h>
#include<fcntl.h>
#include<unistd.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static uint16_t read16(const uint8_t*p){return p[0]|((uint16_t)p[1]<<8);}
static uint32_t read32(const uint8_t*p){return read16(p)|((uint32_t)read16(p+2)<<16);}

static void pci_field(const char*name,uint16_t value){
	printf("%s",name);
	if(value==0xffff)putchar('*');
	else printf("%08X",value);
}

static void pci_class(const char*name,unsigned value,unsigned mask){
	static const char digits[]="0123456789ABCDEF";
	printf("%s",name);
	if(!mask){putchar('*');return;}
	for(int shift=4;shift>=0;shift-=4){
		unsigned bits=(mask>>shift)&15,want=(value>>shift)&bits;
		if(bits==15){putchar(digits[(value>>shift)&15]);continue;}
		if(!bits){putchar('?');continue;}
		putchar('[');
		for(unsigned i=0;i<16;i++)if((i&bits)==want)putchar(digits[i]);
		putchar(']');
	}
}

static bool symbol_bytes(Elf*elf,const GElf_Sym*symbol,const uint8_t**bytes){
	Elf_Scn*section=elf_getscn(elf,symbol->st_shndx);
	GElf_Shdr header;
	if(!section||!gelf_getshdr(section,&header)||symbol->st_value<header.sh_addr)return false;
	uint64_t offset=symbol->st_value-header.sh_addr;
	Elf_Data*data=NULL;
	while((data=elf_getdata(section,data))){
		if(offset<(uint64_t)data->d_off)continue;
		uint64_t at=offset-data->d_off;
		if(at<=data->d_size&&symbol->st_size<=data->d_size-at){*bytes=(uint8_t*)data->d_buf+at;return true;}
	}
	return false;
}

static bool pci_aliases(Elf*elf,const GElf_Sym*symbol,const char*module){
	const uint8_t*data;
	if(!symbol->st_size||symbol->st_size%24||!symbol_bytes(elf,symbol,&data))return false;
	for(size_t at=0;at<symbol->st_size;at+=24){
		const uint8_t*id=data+at;
		uint16_t vendor=read16(id),device=read16(id+2);
		if(!vendor&&!device)break;
		printf("pci:");
		pci_field("v",vendor);pci_field("d",device);
		pci_field("sv",read16(id+4));pci_field("sd",read16(id+6));
		uint32_t cls=read32(id+8),mask=read32(id+12);
		pci_class("bc",cls>>16,mask>>16);
		pci_class("sc",(cls>>8)&255,(mask>>8)&255);
		pci_class("i",cls&255,mask&255);
		printf(" %s\n",module);
	}
	return true;
}

int main(int argc,char**argv){
	if(argc!=4||(strcmp(argv[1],"--aliases")&&strcmp(argv[1],"--symbols")))return 2;
	bool aliases=!strcmp(argv[1],"--aliases"),ok=true;
	if(elf_version(EV_CURRENT)==EV_NONE)return 1;
	int fd=open(argv[2],O_RDONLY);
	if(fd<0){perror(argv[2]);return 1;}
	Elf*elf=elf_begin(fd,ELF_C_READ,NULL);
	GElf_Ehdr header;
	size_t names;
	if(!elf||!gelf_getehdr(elf,&header)||header.e_type!=ET_REL||
		header.e_ident[EI_CLASS]!=ELFCLASS64||header.e_ident[EI_DATA]!=ELFDATA2LSB||
		elf_getshdrstrndx(elf,&names)){ok=false;goto done;}
	Elf_Scn*section=NULL;
	while((section=elf_nextscn(elf,section))){
		GElf_Shdr sh;
		if(!gelf_getshdr(section,&sh)){ok=false;break;}
		const char*section_name=elf_strptr(elf,names,sh.sh_name);
		if(!section_name){ok=false;break;}
		Elf_Data*data=elf_getdata(section,NULL);
		if(!data)continue;
		if(aliases&&!strcmp(section_name,".modinfo")){
			const char*at=data->d_buf;
			size_t left=data->d_size;
			while(left){
				const char*end=memchr(at,0,left);
				if(!end){ok=false;break;}
				if(!strncmp(at,"alias=",6))printf("%s %s\n",at+6,argv[3]);
				left-=end-at+1,at=end+1;
			}
		}
		if(sh.sh_type!=SHT_SYMTAB||!sh.sh_entsize)continue;
		for(size_t i=0;i<sh.sh_size/sh.sh_entsize;i++){
			GElf_Sym symbol;
			if(!gelf_getsym(data,i,&symbol)){ok=false;break;}
			const char*name=elf_strptr(elf,sh.sh_link,symbol.st_name);
			if(!name){ok=false;break;}
			if(aliases&&!strncmp(name,"__mod_pci__",11)&&strstr(name,"_device_table")){
				if(!pci_aliases(elf,&symbol,argv[3]))ok=false;
			}
			if(!aliases&&!strncmp(name,"__export_",9)&&symbol.st_shndx!=SHN_UNDEF){
				GElf_Shdr exported;
				Elf_Scn*owner=elf_getscn(elf,symbol.st_shndx);
				if(owner&&gelf_getshdr(owner,&exported)){
					const char*owner_name=elf_strptr(elf,names,exported.sh_name);
					if(owner_name&&!strcmp(owner_name,".module.exports"))printf("%s %s\n",name+9,argv[3]);
				}
			}
		}
	}
done:
	if(!ok)fprintf(stderr,"invalid module metadata: %s\n",argv[2]);
	if(elf)elf_end(elf);
	close(fd);
	return ok?0:1;
}
