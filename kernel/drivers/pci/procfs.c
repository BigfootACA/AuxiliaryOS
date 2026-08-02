/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible /proc/bus/pci userspace configuration access.
 */

#define TAG "pci-proc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdarg.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<ctype.h>
#include<sys/stat.h>
#include<kernel/log.h>
#include<kernel/filesystem.h>
#include<kernel/pci.h>
#include"pci-internal.h"

#define LINUX_PCIIOC_CONTROLLER ('P'<<24|'C'<<16|'I'<<8)
#define LINUX_PCI_BAR_IO        0x01
#define LINUX_PCI_BAR_MEM64     0x04
#define LINUX_PCI_BAR_PREFETCH  0x08

typedef enum pci_proc_kind{
	PCI_PROC_ROOT,
	PCI_PROC_DEVICES,
	PCI_PROC_BUS,
	PCI_PROC_CONFIG,
}pci_proc_kind;

typedef struct pci_proc_node{
	pci_proc_kind kind;
	uint16_t domain;
	uint8_t bus,devfn;
}pci_proc_node;

typedef struct text_buffer{
	char*data;
	size_t len,capacity;
}text_buffer;

static pci_proc_node root_node={.kind=PCI_PROC_ROOT};

static size_t config_size(const pci_dev*dev){
	return dev&&dev->cfg_size==PCI_CFG_SPACE_EXP_SIZE?
		PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE;
}

static bool proc_bus_has_domain(uint16_t domain){
#ifdef __arm__
	return domain!=0;
#else
	(void)domain;
	return true;
#endif
}

static int format_bus_name(char*name,size_t len,uint16_t domain,uint8_t bus){
	int used;
	if(unlikely(!name||!len))RET(EINVAL);
	if(proc_bus_has_domain(domain))
		used=snprintf(name,len,"%04x:%02x",domain,bus);
	else used=snprintf(name,len,"%02x",bus);
	if(unlikely(used<0||(size_t)used>=len))RET(ENAMETOOLONG);
	return 0;
}

static pci_dev*find_device(uint16_t domain,uint8_t bus,uint8_t devfn){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&
		   dev->bus->number==bus&&dev->devfn==devfn)return dev;
	return NULL;
}

static bool bus_exists(uint16_t domain,uint8_t bus){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&
		   dev->bus->number==bus)return true;
	return false;
}

static void put_le(void*out,uint32_t value,unsigned size){
	uint8_t*p=out;
	for(unsigned i=0;i<size;i++)p[i]=(uint8_t)(value>>(i*8));
}

static uint32_t get_le(const void*in,unsigned size){
	const uint8_t*p=in;
	uint32_t value=0;
	for(unsigned i=0;i<size;i++)value|=(uint32_t)p[i]<<(i*8);
	return value;
}

static int config_read_unit(
	pci_dev*dev,unsigned where,unsigned size,uint8_t*out
){
	uint32_t value=0xffffffff;
	int r=pci_bus_read_config(dev->bus,dev->devfn,where,size,&value);
	if(unlikely(r!=0))RET(r);
	put_le(out,value,size);
	return 0;
}

static int config_write_unit(
	pci_dev*dev,unsigned where,unsigned size,const uint8_t*in
){
	return pci_bus_write_config(
		dev->bus,dev->devfn,where,size,get_le(in,size)
	);
}

/* Match Linux proc_bus_pci_read(), including its alignment decomposition. */
int pci_proc_config_read(
	pci_dev*dev,size_t off,void*buffer,size_t count,size_t*done
){
	uint8_t*out=buffer;
	size_t pos=off,left,size;
	int r;
	if(done)*done=0;
	if(unlikely(!dev||(!buffer&&count)))RET(EINVAL);
	size=config_size(dev);
	if(off>=size||!count)return 0;
	left=MIN(count,size-off);
	if((pos&1)&&left){
		if(unlikely((r=config_read_unit(dev,pos,1,out))!=0))RET(r);
		pos++,out++,left--;
	}
	if((pos&3)&&left>2){
		if(unlikely((r=config_read_unit(dev,pos,2,out))!=0))RET(r);
		pos+=2,out+=2,left-=2;
	}
	while(left>=4){
		if(unlikely((r=config_read_unit(dev,pos,4,out))!=0))RET(r);
		pos+=4,out+=4,left-=4;
	}
	if(left>=2){
		if(unlikely((r=config_read_unit(dev,pos,2,out))!=0))RET(r);
		pos+=2,out+=2,left-=2;
	}
	if(left){
		if(unlikely((r=config_read_unit(dev,pos,1,out))!=0))RET(r);
		pos++;
	}
	if(done)*done=pos-off;
	return 0;
}

/* Match Linux proc_bus_pci_write(), including per-device short writes. */
int pci_proc_config_write(
	pci_dev*dev,size_t off,const void*buffer,size_t count,size_t*done
){
	const uint8_t*in=buffer;
	size_t pos=off,left,size;
	int r;
	if(done)*done=0;
	if(unlikely(!dev||(!buffer&&count)))RET(EINVAL);
	size=config_size(dev);
	if(off>=size||!count)return 0;
	left=MIN(count,size-off);
	if((pos&1)&&left){
		if(unlikely((r=config_write_unit(dev,pos,1,in))!=0))RET(r);
		pos++,in++,left--;
	}
	if((pos&3)&&left>2){
		if(unlikely((r=config_write_unit(dev,pos,2,in))!=0))RET(r);
		pos+=2,in+=2,left-=2;
	}
	while(left>=4){
		if(unlikely((r=config_write_unit(dev,pos,4,in))!=0))RET(r);
		pos+=4,in+=4,left-=4;
	}
	if(left>=2){
		if(unlikely((r=config_write_unit(dev,pos,2,in))!=0))RET(r);
		pos+=2,in+=2,left-=2;
	}
	if(left){
		if(unlikely((r=config_write_unit(dev,pos,1,in))!=0))RET(r);
		pos++;
	}
	if(done)*done=pos-off;
	return 0;
}

static int text_reserve(text_buffer*b,size_t extra){
	size_t want,capacity;
	char*data;
	if(unlikely(extra>SIZE_MAX-b->len-1))RET(EOVERFLOW);
	want=b->len+extra+1;
	if(want<=b->capacity)return 0;
	capacity=b->capacity?:512;
	while(capacity<want){
		if(unlikely(capacity>SIZE_MAX/2)){capacity=want;break;}
		capacity*=2;
	}
	if(unlikely(!(data=realloc(b->data,capacity))))RET(ENOMEM);
	b->data=data,b->capacity=capacity;
	return 0;
}

static int text_append(text_buffer*b,const char*data,size_t len){
	CHKRET(text_reserve(b,len));
	memcpy(b->data+b->len,data,len);
	b->len+=len,b->data[b->len]=0;
	return 0;
}

static uint64_t resource_start(const struct pci_resource*r){
	uint64_t flags=0;
	if(!r||!r->size)return 0;
	if(r->flags&PCI_RESOURCE_IO)flags|=LINUX_PCI_BAR_IO;
	if(r->flags&PCI_RESOURCE_MEM64)flags|=LINUX_PCI_BAR_MEM64;
	if(r->flags&PCI_RESOURCE_PREFETCH)flags|=LINUX_PCI_BAR_PREFETCH;
	return r->bus_addr|flags;
}

static int append_device(text_buffer*b,const pci_dev*dev){
	char line[640];
	size_t used=0;
	int n;
	if(unlikely(!dev||!dev->bus))RET(EINVAL);
	n=snprintf(line,sizeof(line),"%02x%02x\t%04x%04x\t%x",
		dev->bus->number,dev->devfn,dev->vendor,dev->device,
		dev->irq<0?0:dev->irq);
	if(unlikely(n<0||(size_t)n>=sizeof(line)))RET(EOVERFLOW);
	used=(size_t)n;
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
		n=snprintf(line+used,sizeof(line)-used,"\t%16llx",
			(unsigned long long)resource_start(&dev->resource[i]));
		if(unlikely(n<0||(size_t)n>=sizeof(line)-used))RET(EOVERFLOW);
		used+=(size_t)n;
	}
	for(unsigned i=0;i<PCI_NUM_RESOURCES;i++){
		n=snprintf(line+used,sizeof(line)-used,"\t%16llx",
			(unsigned long long)dev->resource[i].size);
		if(unlikely(n<0||(size_t)n>=sizeof(line)-used))RET(EOVERFLOW);
		used+=(size_t)n;
	}
	if(dev->driver&&dev->driver->name){
		n=snprintf(line+used,sizeof(line)-used,"\t%s",dev->driver->name);
		if(unlikely(n<0||(size_t)n>=sizeof(line)-used))RET(EOVERFLOW);
		used+=(size_t)n;
	}else line[used++]='\t';
	if(unlikely(used+1>=sizeof(line)))RET(EOVERFLOW);
	line[used++]='\n';
	return text_append(b,line,used);
}

static int build_devices(text_buffer*b){
	pci_dev*dev=NULL;
	int r;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev)))
		if(unlikely((r=append_device(b,dev))!=0))return r;
	return 0;
}

static bool parse_hex(const char*s,size_t len,unsigned*out){
	unsigned value=0;
	if(!s||!len)return false;
	for(size_t i=0;i<len;i++){
		unsigned digit;
		if(s[i]>='0'&&s[i]<='9')digit=(unsigned)(s[i]-'0');
		else if(s[i]>='a'&&s[i]<='f')digit=(unsigned)(s[i]-'a'+10);
		else if(s[i]>='A'&&s[i]<='F')digit=(unsigned)(s[i]-'A'+10);
		else return false;
		value=(value<<4)|digit;
	}
	if(out)*out=value;
	return true;
}

static bool parse_bus(const char*name,uint16_t*domain,uint8_t*bus){
	unsigned d=0,b;
	size_t len=name?strlen(name):0;
	if(len==2){
		if(!parse_hex(name,2,&b))return false;
	}else if(len==7&&name[4]==':'){
		if(!parse_hex(name,4,&d)||!parse_hex(name+5,2,&b))return false;
	}else return false;
	if(domain)*domain=(uint16_t)d;
	if(bus)*bus=(uint8_t)b;
	return true;
}

static bool parse_function(const char*name,uint8_t*devfn){
	unsigned slot,func;
	if(!name||strlen(name)!=4||name[2]!='.'||
	   !parse_hex(name,2,&slot)||!parse_hex(name+3,1,&func)||slot>31||func>7)
		return false;
	if(devfn)*devfn=PCI_DEVFN(slot,func);
	return true;
}

static pci_proc_node*new_node(
	pci_proc_kind kind,uint16_t domain,uint8_t bus,uint8_t devfn
){
	pci_proc_node*n=zalloc(sizeof(*n));
	if(!n)return NULL;
	n->kind=kind,n->domain=domain,n->bus=bus,n->devfn=devfn;
	return n;
}

static int proc_mount(filesystem*fs,file*root){
	(void)fs;
	if(unlikely(!root))RET(EINVAL);
	root->userdata=&root_node;
	root->type=FILE_FOLDER;
	root->mode=S_IRUSR|S_IXUSR|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH;
	return 0;
}

static int proc_open(file*parent,file**out,const char*name,file_flag flag){
	pci_proc_node*p,*n=NULL;
	file*fo;
	uint16_t domain;
	uint8_t bus,devfn;
	bool found=false;
	(void)flag;
	if(unlikely(!parent||!out||!name||(p=parent->userdata)==NULL))RET(EINVAL);
	if(p->kind==PCI_PROC_ROOT){
		if(strcmp(name,"devices")==0){
			found=true;
			n=new_node(PCI_PROC_DEVICES,0,0,0);
		}else if(parse_bus(name,&domain,&bus)){
			char canonical[8];
			if(format_bus_name(canonical,sizeof(canonical),domain,bus)==0&&
			   strcmp(name,canonical)==0&&bus_exists(domain,bus)){
				found=true;
				n=new_node(PCI_PROC_BUS,domain,bus,0);
			}
		}
	}else if(p->kind==PCI_PROC_BUS&&parse_function(name,&devfn)&&
	         find_device(p->domain,p->bus,devfn)){
		found=true;
		n=new_node(PCI_PROC_CONFIG,p->domain,p->bus,devfn);
	}
	else if(p->kind!=PCI_PROC_BUS)RET(ENOTDIR);
	if(unlikely(!found))RET(ENOENT);
	if(unlikely(!n))RET(ENOMEM);
	if(unlikely(!(fo=file_new_child(parent,name,
		n->kind==PCI_PROC_BUS?FILE_FOLDER:FILE_NORMAL)))){
		free(n);
		RET(ENOMEM);
	}
	fo->userdata=n;
	fo->mode=n->kind==PCI_PROC_CONFIG?
		(S_IRUSR|S_IWUSR|S_IRGRP|S_IROTH):
		(S_IRUSR|S_IXUSR|S_IRGRP|S_IXGRP|S_IROTH|S_IXOTH);
	if(n->kind==PCI_PROC_DEVICES)fo->mode=S_IRUSR|S_IRGRP|S_IROTH;
	*out=fo;
	return 0;
}

static int proc_close(file*fo){
	if(unlikely(!fo))RET(EINVAL);
	if(fo->userdata&&fo->userdata!=&root_node)free(fo->userdata);
	fo->userdata=NULL;
	return 0;
}

static int proc_read(file*fo,void*buffer,size_t count,size_t*done){
	pci_proc_node*n;
	pci_dev*dev;
	text_buffer text={0};
	size_t copy=0;
	int r=0;
	if(unlikely(!fo||!buffer||!done||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(fo->pos<0))RET(EINVAL);
	if(n->kind==PCI_PROC_CONFIG){
		if(unlikely(!(dev=find_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		r=pci_proc_config_read(dev,(size_t)fo->pos,buffer,count,&copy);
	}else if(n->kind==PCI_PROC_DEVICES){
		if(unlikely((r=build_devices(&text))!=0))goto out;
		if((size_t)fo->pos<text.len){
			copy=MIN(count,text.len-(size_t)fo->pos);
			memcpy(buffer,text.data+fo->pos,copy);
		}
	}else r=EISDIR;
	if(r==0)fo->pos+=(off_t)copy;
	out:
	free(text.data);
	*done=copy;
	return r;
}

static int proc_write(file*fo,const void*buffer,size_t count,size_t*done){
	pci_proc_node*n;
	pci_dev*dev;
	size_t wrote=0;
	int r;
	if(unlikely(!fo||!buffer||!done||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(fo->pos<0))RET(EINVAL);
	if(unlikely(n->kind!=PCI_PROC_CONFIG))RET(n->kind==PCI_PROC_BUS?EISDIR:EPERM);
	if(unlikely(!(dev=find_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
	r=pci_proc_config_write(dev,(size_t)fo->pos,buffer,count,&wrote);
	if(r==0)fo->pos+=(off_t)wrote;
	*done=wrote;
	return r;
}

static int proc_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	pci_proc_node*n;
	(void)value;(void)mm;
	if(unlikely(!fo||!result||(n=fo->userdata)==NULL))RET(EINVAL);
	if(unlikely(n->kind!=PCI_PROC_CONFIG))RET(EINVAL);
	if(unlikely(!find_device(n->domain,n->bus,n->devfn)))RET(ENODEV);
	if(action!=LINUX_PCIIOC_CONTROLLER)RET(EINVAL);
	*result=(intn_t)n->domain;
	return 0;
}

static int proc_set_pos(file*fo,off_t pos){
	pci_proc_node*n;
	pci_dev*dev;
	if(unlikely(!fo||pos<0||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PCI_PROC_CONFIG){
		if(unlikely(!(dev=find_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		if(unlikely((uint64_t)pos>config_size(dev)))RET(EINVAL);
	}
	fo->pos=pos;
	return 0;
}

static bool bus_seen_before(pci_dev*stop,uint16_t domain,uint8_t bus){
	pci_dev*dev=NULL;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))&&dev!=stop)
		if(dev->bus&&dev->bus->domain&&dev->bus->domain->number==domain&&
		   dev->bus->number==bus)return true;
	return false;
}

static int root_readdir(size_t index,char*name,size_t len){
	pci_dev*dev=NULL;
	size_t at=0;
	if(index==0){
		if(unlikely(strlcpy(name,"devices",len)>=len))RET(ENAMETOOLONG);
		return 0;
	}
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))){
		uint16_t domain;
		uint8_t bus;
		if(!dev->bus||!dev->bus->domain)continue;
		domain=dev->bus->domain->number,bus=dev->bus->number;
		if(bus_seen_before(dev,domain,bus))continue;
		if(++at!=index)continue;
		return format_bus_name(name,len,domain,bus);
	}
	RET(ENOENT);
}

static int bus_readdir(pci_proc_node*n,size_t index,char*name,size_t len){
	pci_dev*dev=NULL;
	size_t at=0;
	while((dev=pci_get_device(PCI_ANY_ID,PCI_ANY_ID,dev))){
		if(!dev->bus||!dev->bus->domain||
		   dev->bus->domain->number!=n->domain||dev->bus->number!=n->bus)
			continue;
		if(at++!=index)continue;
		if(unlikely(snprintf(name,len,"%02x.%x",PCI_SLOT(dev->devfn),
		   PCI_FUNC(dev->devfn))>=(int)len))RET(ENAMETOOLONG);
		return 0;
	}
	RET(ENOENT);
}

static int proc_readdir(file*fo,size_t index,char*name,size_t len){
	pci_proc_node*n;
	if(unlikely(!fo||!name||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PCI_PROC_ROOT)return root_readdir(index,name,len);
	if(n->kind==PCI_PROC_BUS)return bus_readdir(n,index,name,len);
	RET(ENOTDIR);
}

static int proc_get_size(file*fo,size_t*size){
	pci_proc_node*n;
	pci_dev*dev;
	text_buffer text={0};
	int r;
	if(unlikely(!fo||!size||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PCI_PROC_CONFIG){
		if(unlikely(!(dev=find_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		*size=config_size(dev);
		return 0;
	}
	if(unlikely(n->kind!=PCI_PROC_DEVICES))RET(EISDIR);
	r=build_devices(&text);
	*size=text.len;
	free(text.data);
	return r;
}

static fs_driver pci_proc_driver={
	.name="pci-proc",
	.fs_mount=proc_mount,
	.fs_open=proc_open,
	.fs_close=proc_close,
	.fs_read=proc_read,
	.fs_write=proc_write,
	.fs_ioctl=proc_ioctl,
	.fs_readdir=proc_readdir,
	.fs_set_pos=proc_set_pos,
	.fs_get_size=proc_get_size,
};

int pci_procfs_init(void){
	file*proc=NULL,*bus=NULL,*pci=NULL;
	int r;
	if(unlikely((r=fs_driver_register(&pci_proc_driver))!=0&&r!=EEXIST))RET(r);
	if(unlikely((r=file_open(NULL,&proc,"/proc",
	   FILE_READ|FILE_CREATE|FILE_DIR))!=0))goto out;
	if(unlikely((r=file_open(proc,&bus,"bus",
	   FILE_READ|FILE_CREATE|FILE_DIR))!=0))goto out;
	if(unlikely((r=file_open(bus,&pci,"pci",
	   FILE_READ|FILE_CREATE|FILE_DIR))!=0))goto out;
	r=filesystem_mount(pci,"pci-proc","pci",NULL,NULL);
	out:
	if(pci)file_unref(pci);
	if(bus)file_unref(bus);
	if(proc)file_unref(proc);
	if(r!=0)log_error("cannot mount /proc/bus/pci: %s",strerror(r));
	return r;
}
