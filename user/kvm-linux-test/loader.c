/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vmm.h"
#include<libfdt.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<fcntl.h>
#include<unistd.h>
#include<errno.h>
#include<string.h>

static uint64_t little64(const uint8_t*data){
	uint64_t value=0;
	for(unsigned index=0;index<8;index++)value|=(uint64_t)data[index]<<(8*index);
	return value;
}

static int load(const char*path,uint8_t*destination,size_t limit,size_t*length){
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	struct stat info;
	int result=-1;
	if(fstat(fd,&info))goto done;
	if(info.st_size<=0||(uint64_t)info.st_size>limit){
		errno=EFBIG;
		goto done;
	}
	*length=(size_t)info.st_size;
	for(size_t offset=0;offset<*length;){
		ssize_t size=read(fd,destination+offset,*length-offset);
		if(size<0&&errno==EINTR)continue;
		if(size<=0){
			if(!size)errno=EIO;
			goto done;
		}
		offset+=size;
	}
	result=0;
done:
	close(fd);
	return result;
}

static bool region(const void*tree,int node,unsigned index,uint64_t address,uint64_t minimum){
	int length;
	const fdt32_t*reg=fdt_getprop(tree,node,"reg",&length);
	if(!reg||length<(index+1)*4*sizeof(*reg))return false;
	reg+=index*4;
	uint64_t start=((uint64_t)fdt32_to_cpu(reg[0])<<32)|fdt32_to_cpu(reg[1]);
	uint64_t size=((uint64_t)fdt32_to_cpu(reg[2])<<32)|fdt32_to_cpu(reg[3]);
	return start==address&&size>=minimum;
}

static int topology(vmm_machine*machine,void*tree,size_t length){
	if(fdt_check_full(tree,length))goto invalid;
	int root=fdt_path_offset(tree,"/cpus");
	if(root<0||fdt_address_cells(tree,root)!=1||fdt_size_cells(tree,root)!=0)goto invalid;
	unsigned mask=0;
	int node;
	fdt_for_each_subnode(node,tree,root){
		int size;
		const char*type=fdt_getprop(tree,node,"device_type",&size);
		if(!type||size!=4||memcmp(type,"cpu",4))continue;
		const char*status=fdt_getprop(tree,node,"status",&size);
		if(status&&(size!=5||memcmp(status,"okay",5)))continue;
		const fdt32_t*id=fdt_getprop(tree,node,"reg",&size);
		if(!id||size!=sizeof(*id))goto invalid;
		unsigned index=fdt32_to_cpu(*id);
		if(index>=VMM_MAX_CPUS||(mask&(1U<<index)))goto invalid;
		mask|=1U<<index;
		machine->cpu_count++;
	}
	if(!mask||mask!=(1U<<machine->cpu_count)-1)goto invalid;
	int size;
	const fdt32_t*parent=fdt_getprop(tree,0,"interrupt-parent",&size);
	if(!parent||size!=sizeof(*parent))goto invalid;
	int gic=fdt_node_offset_by_phandle(tree,fdt32_to_cpu(*parent));
	if(gic<0||!region(tree,gic,0,GUEST_DIST,4096))goto invalid;
	if(!fdt_node_check_compatible(tree,gic,"arm,cortex-a15-gic")){
		machine->gic_kind=VMM_GIC_V2;
		if(!region(tree,gic,1,GUEST_GICC,KVM_VGIC_V2_CPU_SIZE))goto invalid;
	}else if(!fdt_node_check_compatible(tree,gic,"arm,gic-v3")){
		machine->gic_kind=VMM_GIC_V3;
		if(!region(tree,gic,0,GUEST_DIST,KVM_VGIC_V3_DIST_SIZE))goto invalid;
		if(!region(tree,gic,1,GUEST_REDIST,machine->cpu_count*KVM_VGIC_V3_REDIST_SIZE))goto invalid;
	}else goto invalid;
	return 0;
invalid:
	errno=EINVAL;
	return -1;
}

int vmm_load(vmm_machine*machine,const char*kernel,const char*initrd,const char*dtb){
	machine->ram=mmap(NULL,GUEST_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(machine->ram==MAP_FAILED)return -1;
	uint8_t*ram=machine->ram;
	size_t length;
	if(load(kernel,ram,GUEST_INITRD,&length))return -1;
	if(length<64||memcmp(ram+56,"ARM\x64",4))goto invalid;
	uint64_t offset=little64(ram+8),image_size=little64(ram+16);
	if(offset>GUEST_INITRD-length||image_size>GUEST_INITRD-offset)goto invalid;
	memmove(ram+offset,ram,length);
	if(offset)memset(ram,0,offset);
	machine->entry=GUEST_RAM+offset;
	if(load(initrd,ram+GUEST_INITRD,GUEST_DTB-GUEST_INITRD,&length))return -1;
	if(load(dtb,ram+GUEST_DTB,GUEST_SIZE-GUEST_DTB,&length))return -1;
	return topology(machine,ram+GUEST_DTB,length);
invalid:
	errno=ENOEXEC;
	return -1;
}
