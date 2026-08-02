/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"pci-common.h"

typedef struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
}linux_dirent64;

static_assert(offsetof(linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

static bool hex_value(const char*text,size_t len,uint32_t limit,uint32_t*out){
	uint32_t value=0;
	if(!text||!len)return false;
	for(size_t i=0;i<len;i++){
		uint32_t digit;
		if(text[i]>='0'&&text[i]<='9')digit=(uint32_t)(text[i]-'0');
		else if(text[i]>='a'&&text[i]<='f')digit=(uint32_t)(text[i]-'a'+10);
		else if(text[i]>='A'&&text[i]<='F')digit=(uint32_t)(text[i]-'A'+10);
		else return false;
		if(digit>limit||value>(limit-digit)/16)return false;
		value=value*16+digit;
	}
	if(out)*out=value;
	return true;
}

static bool parse_bus_name(const char*name,uint16_t*domain,uint8_t*bus){
	uint32_t d=0,b;
	size_t len=name?strlen(name):0;
	if(len==2){
		if(!hex_value(name,2,0xff,&b))return false;
	}else if(len==7&&name[4]==':'){
		if(!hex_value(name,4,0xffff,&d)||
		   !hex_value(name+5,2,0xff,&b))return false;
	}else return false;
	*domain=(uint16_t)d,*bus=(uint8_t)b;
	return true;
}

static bool parse_function_name(const char*name,uint8_t*devfn){
	uint32_t slot,function;
	if(!name||strlen(name)!=4||name[2]!='.'||
	   !hex_value(name,2,31,&slot)||!hex_value(name+3,1,7,&function))
		return false;
	*devfn=PCI_DEVFN(slot,function);
	return true;
}

int ktool_pci_config_read(int fd,unsigned offset,void*data,size_t size){
	uint8_t*out=data;
	size_t done=0;
	if(offset>KTOOL_PCI_CONFIG_SIZE||size>KTOOL_PCI_CONFIG_SIZE-offset){
		errno=EINVAL;
		return -1;
	}
	if(lseek(fd,(off_t)offset,SEEK_SET)<0)return -1;
	while(done<size){
		ssize_t got=read(fd,out+done,size-done);
		if(got<0&&errno==EINTR)continue;
		if(got<=0){if(!got)errno=EIO;return -1;}
		done+=(size_t)got;
	}
	return 0;
}

int ktool_pci_config_write(int fd,unsigned offset,const void*data,size_t size){
	const uint8_t*in=data;
	size_t done=0;
	if(offset>KTOOL_PCI_CONFIG_SIZE||size>KTOOL_PCI_CONFIG_SIZE-offset){
		errno=EINVAL;
		return -1;
	}
	if(lseek(fd,(off_t)offset,SEEK_SET)<0)return -1;
	while(done<size){
		ssize_t put=write(fd,in+done,size-done);
		if(put<0&&errno==EINTR)continue;
		if(put<=0){if(!put)errno=EIO;return -1;}
		done+=(size_t)put;
	}
	return 0;
}

uint32_t ktool_pci_get(const uint8_t*data,unsigned offset,unsigned size){
	uint32_t value=0;
	if(!data||(size!=1&&size!=2&&size!=4))return 0;
	for(unsigned i=0;i<size;i++)value|=(uint32_t)data[offset+i]<<(i*8);
	return value;
}

static int scan_bus(
	const char*bus_name,uint16_t domain,uint8_t bus,bool write,
	ktool_pci_callback callback,void*data
){
	char directory[64];
	union{uint64_t alignment;char bytes[1024];}records;
	struct stat st;
	int dfd=-1,status=0;
	ssize_t got;
	if(snprintf(directory,sizeof(directory),"/proc/bus/pci/%s",bus_name)>=
	   (int)sizeof(directory)){errno=ENAMETOOLONG;return -1;}
	if((dfd=open(directory,O_RDONLY|O_DIRECTORY))<0)return -1;
	while((got=getdents64(dfd,records.bytes,sizeof(records.bytes)))!=0){
		if(got<0){if(errno==EINTR)continue;status=-1;break;}
		for(size_t at=0;at<(size_t)got;){
			linux_dirent64*entry;
			ktool_pci_device device={.domain=domain,.bus=bus,.fd=-1};
			int controller;
			if((size_t)got-at<offsetof(linux_dirent64,name)){
				errno=EIO,status=-1;
				break;
			}
			entry=(linux_dirent64*)(records.bytes+at);
			if(entry->reclen<offsetof(linux_dirent64,name)+1||
			   entry->reclen>(size_t)got-at||(entry->reclen&7)||
			   !memchr(entry->name,0,
			   entry->reclen-offsetof(linux_dirent64,name))){
				errno=EIO,status=-1;
				break;
			}
			at+=entry->reclen;
			if(!parse_function_name(entry->name,&device.devfn))continue;
			if(snprintf(device.path,sizeof(device.path),"%s/%s",
			   directory,entry->name)>=(int)sizeof(device.path))continue;
			device.fd=open(device.path,write?O_RDWR:O_RDONLY);
			if(device.fd<0)continue;
			if(fstat(device.fd,&st)<0||
			   (st.st_size!=PCI_CFG_SPACE_SIZE&&
			   st.st_size!=PCI_CFG_SPACE_EXP_SIZE)){
				close(device.fd);
				continue;
			}
			device.config_size=(size_t)st.st_size;
			controller=ioctl(device.fd,PCIIOC_CONTROLLER,0);
			if(controller>=0&&controller<=0xffff)
				device.domain=(uint16_t)controller;
			if(ktool_pci_config_read(device.fd,0,device.header,
			   sizeof(device.header))==0)
				status=callback(&device,data);
			close(device.fd);
			if(status)break;
		}
		if(status)break;
	}
	close(dfd);
	return status;
}

int ktool_pci_scan(bool write,ktool_pci_callback callback,void*data){
	union{uint64_t alignment;char bytes[1024];}records;
	int fd,status=0;
	ssize_t got;
	if(!callback){errno=EINVAL;return -1;}
	if((fd=open("/proc/bus/pci",O_RDONLY|O_DIRECTORY))<0)return -1;
	while((got=getdents64(fd,records.bytes,sizeof(records.bytes)))!=0){
		if(got<0){if(errno==EINTR)continue;status=-1;break;}
		for(size_t at=0;at<(size_t)got;){
			linux_dirent64*entry;
			uint16_t domain;
			uint8_t bus;
			if((size_t)got-at<offsetof(linux_dirent64,name)){
				errno=EIO,status=-1;
				break;
			}
			entry=(linux_dirent64*)(records.bytes+at);
			if(entry->reclen<offsetof(linux_dirent64,name)+1||
			   entry->reclen>(size_t)got-at||(entry->reclen&7)||
			   !memchr(entry->name,0,
			   entry->reclen-offsetof(linux_dirent64,name))){
				errno=EIO,status=-1;
				break;
			}
			at+=entry->reclen;
			if(!parse_bus_name(entry->name,&domain,&bus))continue;
			status=scan_bus(entry->name,domain,bus,write,callback,data);
			if(status)break;
		}
		if(status)break;
	}
	close(fd);
	return status;
}

static bool selector_component(
	const char*text,size_t len,uint32_t limit,bool*set,uint32_t*out
){
	if(!len||((len==1)&&(text[0]=='*'))){*set=false;return true;}
	if(!hex_value(text,len,limit,out))return false;
	*set=true;
	return true;
}

static bool class_component(const char*text,uint16_t*value,uint16_t*mask){
	size_t len=text?strlen(text):0;
	uint16_t v=0,m=0;
	if(!len){*value=*mask=0;return true;}
	if(len>4)return false;
	for(size_t i=0;i<len;i++){
		unsigned digit;
		v<<=4,m<<=4;
		if(text[i]=='x'||text[i]=='X')continue;
		if(text[i]>='0'&&text[i]<='9')digit=(unsigned)(text[i]-'0');
		else if(text[i]>='a'&&text[i]<='f')digit=(unsigned)(text[i]-'a'+10);
		else if(text[i]>='A'&&text[i]<='F')digit=(unsigned)(text[i]-'A'+10);
		else return false;
		v|=(uint16_t)digit,m|=0xf;
	}
	*value=v,*mask=m;
	return true;
}

bool ktool_pci_parse_bdf(const char*text,ktool_pci_selector*s){
	char copy[32],*dot,*first,*second;
	uint32_t value;
	if(!text||!s||strlen(text)>=sizeof(copy))return false;
	s->domain_set=s->bus_set=s->slot_set=s->function_set=false;
	strlcpy(copy,text,sizeof(copy));
	dot=strchr(copy,'.');
	if(dot){
		if(strchr(dot+1,'.')||!selector_component(dot+1,strlen(dot+1),7,
		   &s->function_set,&value))return false;
		s->function=(uint8_t)value,*dot=0;
	}
	first=strchr(copy,':');
	second=first?strchr(first+1,':'):NULL;
	if(second&&strchr(second+1,':'))return false;
	if(second){
		if(!selector_component(copy,(size_t)(first-copy),0xffff,
		   &s->domain_set,&value))return false;
		s->domain=(uint16_t)value;
		if(!selector_component(first+1,(size_t)(second-first-1),0xff,
		   &s->bus_set,&value))return false;
		s->bus=(uint8_t)value;
		if(!selector_component(second+1,strlen(second+1),31,
		   &s->slot_set,&value))return false;
		s->slot=(uint8_t)value;
	}else if(first){
		if(!selector_component(copy,(size_t)(first-copy),0xff,
		   &s->bus_set,&value))return false;
		s->bus=(uint8_t)value;
		if(!selector_component(first+1,strlen(first+1),31,
		   &s->slot_set,&value))return false;
		s->slot=(uint8_t)value;
	}else{
		if(!selector_component(copy,strlen(copy),31,&s->slot_set,&value))
			return false;
		s->slot=(uint8_t)value;
	}
	return true;
}

bool ktool_pci_parse_id(const char*text,ktool_pci_selector*s){
	char copy[40],*first,*second,*third;
	uint32_t value;
	if(!text||!s||strlen(text)>=sizeof(copy))return false;
	s->vendor_set=s->device_set=s->class_set=s->prog_if_set=false;
	strlcpy(copy,text,sizeof(copy));
	first=strchr(copy,':');
	if(!first)return false;
	*first++=0,second=strchr(first,':');
	if(second)*second++=0,third=strchr(second,':');
	else third=NULL;
	if(third)*third++=0;
	if(strchr(first,':')||(second&&strchr(second,':'))||
	   (third&&strchr(third,':')))return false;
	if(!selector_component(copy,strlen(copy),0xffff,&s->vendor_set,&value))
		return false;
	s->vendor=(uint16_t)value;
	if(!selector_component(first,strlen(first),0xffff,&s->device_set,&value))
		return false;
	s->device=(uint16_t)value;
	if(second){
		if(!class_component(second,&s->class_code,&s->class_mask))return false;
		s->class_set=s->class_mask!=0;
	}
	if(third&&*third&&strcmp(third,"*")){
		if(!selector_component(third,strlen(third),0xff,&s->prog_if_set,&value))
			return false;
		s->prog_if=(uint8_t)value;
	}
	return true;
}

bool ktool_pci_match(const ktool_pci_device*d,const ktool_pci_selector*s){
	uint16_t vendor,device;
	uint16_t class_code;
	uint8_t prog_if;
	if(!d||!s)return false;
	if(s->domain_set&&s->domain!=d->domain)return false;
	if(s->bus_set&&s->bus!=d->bus)return false;
	if(s->slot_set&&s->slot!=PCI_SLOT(d->devfn))return false;
	if(s->function_set&&s->function!=PCI_FUNC(d->devfn))return false;
	vendor=(uint16_t)ktool_pci_get(d->header,PCI_VENDOR_ID,2);
	device=(uint16_t)ktool_pci_get(d->header,PCI_DEVICE_ID,2);
	class_code=(uint16_t)ktool_pci_get(d->header,PCI_CLASS_DEVICE,2);
	prog_if=d->header[PCI_CLASS_PROG];
	if(s->vendor_set&&s->vendor!=vendor)return false;
	if(s->device_set&&s->device!=device)return false;
	if(s->class_set&&((s->class_code^class_code)&s->class_mask))return false;
	if(s->prog_if_set&&s->prog_if!=prog_if)return false;
	return true;
}

void ktool_pci_address(const ktool_pci_device*d,char*out,size_t len){
	if(!d||!out||!len)return;
	snprintf(out,len,"%04x:%02x:%02x.%x",d->domain,d->bus,
		PCI_SLOT(d->devfn),PCI_FUNC(d->devfn));
}

unsigned ktool_pci_find_capability(int fd,uint8_t id){
	uint8_t header[64],pos;
	uint64_t seen=0;
	unsigned ttl=48;
	if(ktool_pci_config_read(fd,0,header,sizeof(header))<0||
	   !(ktool_pci_get(header,PCI_STATUS,2)&PCI_STATUS_CAP_LIST))return 0;
	pos=header[(header[PCI_HEADER_TYPE]&PCI_HEADER_TYPE_MASK)==
		PCI_HEADER_TYPE_CARDBUS?0x14:PCI_CAPABILITY_LIST];
	while(ttl--&&pos){
		uint8_t capability[2];
		pos&=(uint8_t)~3U;
		if(pos<0x40||pos>0xfc||(seen&(1ULL<<(pos>>2))))return 0;
		seen|=1ULL<<(pos>>2);
		if(ktool_pci_config_read(fd,pos,capability,sizeof(capability))<0)return 0;
		if(capability[PCI_CAP_LIST_ID]==id)return pos;
		pos=capability[PCI_CAP_LIST_NEXT];
	}
	return 0;
}

unsigned ktool_pci_find_ext_capability(int fd,uint16_t id){
	unsigned pos=0x100,ttl=256;
	while(ttl--){
		uint8_t raw[4];
		uint32_t header;
		if(ktool_pci_config_read(fd,pos,raw,sizeof(raw))<0)return 0;
		header=ktool_pci_get(raw,0,4);
		if(PCI_EXT_CAP_ID(header)==0||PCI_EXT_CAP_ID(header)==0xffff)return 0;
		if(PCI_EXT_CAP_ID(header)==id)return pos;
		pos=PCI_EXT_CAP_NEXT(header);
		if(pos<0x100||pos>0xffc||(pos&3))return 0;
	}
	return 0;
}
