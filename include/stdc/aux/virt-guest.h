/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_VIRT_GUEST_H
#define AUX_VIRT_GUEST_H
#include<libfdt.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<string.h>

#define AUX_VIRT_TINY_BASE UINT64_C(0x80000000)
#define AUX_VIRT_TINY_MEMORY (32*1024*1024)
#define AUX_VIRT_TINY_DTB_OFFSET (2*1024*1024)
#define AUX_VIRT_TINY_DTB_SIZE (2*1024*1024)

static inline int aux_virt_guest_fdt(void*data,size_t size,uint64_t base,uint64_t memory,unsigned cpus){
	if(!data||size>INT32_MAX||!memory||!cpus||cpus>8)return EINVAL;
	memset(data,0,size);
	int error;
	fdt64_t region[4];
	fdt32_t cells[12];
#define VDT(_call) do{if((error=(_call))<0)return error==-FDT_ERR_NOSPACE?ENOSPC:EINVAL;}while(0)
	VDT(fdt_create(data,size));
	VDT(fdt_finish_reservemap(data));
	VDT(fdt_begin_node(data,""));
	VDT(fdt_property_u32(data,"#address-cells",2));
	VDT(fdt_property_u32(data,"#size-cells",2));
	VDT(fdt_property_u32(data,"interrupt-parent",1));
	VDT(fdt_property_string(data,"compatible","auxiliary,virtual-machine"));
	VDT(fdt_begin_node(data,"memory"));
	VDT(fdt_property_string(data,"device_type","memory"));
	region[0]=cpu_to_fdt64(base);region[1]=cpu_to_fdt64(memory);
	VDT(fdt_property(data,"reg",region,16));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"cpus"));
	VDT(fdt_property_u32(data,"#address-cells",1));
	VDT(fdt_property_u32(data,"#size-cells",0));
	for(unsigned i=0;i<cpus;i++){
		char name[]="cpu@0";name[4]='0'+i;
		VDT(fdt_begin_node(data,name));
		VDT(fdt_property_string(data,"device_type","cpu"));
		VDT(fdt_property_string(data,"compatible","arm,armv8"));
		VDT(fdt_property_string(data,"enable-method","psci"));
		VDT(fdt_property_u32(data,"reg",i));
		VDT(fdt_property_u32(data,"phandle",16+i));
		VDT(fdt_end_node(data));
	}
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"psci"));
	VDT(fdt_property_string(data,"compatible","arm,psci-1.0"));
	VDT(fdt_property_string(data,"method","hvc"));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"interrupt-controller@8000000"));
	VDT(fdt_property_string(data,"compatible","arm,gic-v3"));
	VDT(fdt_property_u32(data,"#interrupt-cells",3));
	VDT(fdt_property_u32(data,"#address-cells",2));
	VDT(fdt_property_u32(data,"#size-cells",2));
	VDT(fdt_property(data,"interrupt-controller",NULL,0));
	VDT(fdt_property_u32(data,"phandle",1));
	region[0]=cpu_to_fdt64(0x8000000);region[1]=cpu_to_fdt64(0x10000);
	region[2]=cpu_to_fdt64(0x80a0000);region[3]=cpu_to_fdt64(0x200000);
	VDT(fdt_property(data,"reg",region,sizeof(region)));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"timer"));
	VDT(fdt_property_string(data,"compatible","arm,armv8-timer"));
	for(unsigned i=0;i<4;i++){
		static const unsigned irqs[]={13,14,11,10};
		cells[i*3]=cpu_to_fdt32(1);cells[i*3+1]=cpu_to_fdt32(irqs[i]);cells[i*3+2]=cpu_to_fdt32(4);
	}
	VDT(fdt_property(data,"interrupts",cells,sizeof(cells)));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"gunyah-vm-config"));
	VDT(fdt_property_string(data,"image-name","auxiliary-vm"));
	VDT(fdt_property_string(data,"os-type","linux"));
	VDT(fdt_begin_node(data,"memory"));
	VDT(fdt_property_u32(data,"#address-cells",2));
	VDT(fdt_property_u32(data,"#size-cells",2));
	VDT(fdt_property_u64(data,"base-address",base));
	VDT(fdt_property_u64(data,"size-max",memory));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"interrupts"));
	VDT(fdt_property_u32(data,"config",1));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"vcpus"));
	VDT(fdt_property_string(data,"affinity","proxy"));
	VDT(fdt_end_node(data));
	VDT(fdt_begin_node(data,"vdevices"));
	VDT(fdt_property_string(data,"generate","/hypervisor"));
	VDT(fdt_begin_node(data,"bell-1"));
	VDT(fdt_property_string(data,"vdevice-type","doorbell"));
	VDT(fdt_property_string(data,"generate","/hypervisor/bell-1"));
	VDT(fdt_property_u32(data,"label",1));
	VDT(fdt_property(data,"peer-default",NULL,0));
	VDT(fdt_property(data,"source-can-clear",NULL,0));
	cells[0]=0;cells[1]=cpu_to_fdt32(1);cells[2]=cpu_to_fdt32(1);
	VDT(fdt_property(data,"interrupts",cells,12));
	VDT(fdt_end_node(data));
	VDT(fdt_end_node(data));
	VDT(fdt_end_node(data));
	VDT(fdt_end_node(data));
	VDT(fdt_finish(data));
	memset((uint8_t*)data+fdt_totalsize(data),0,size-fdt_totalsize(data));
#undef VDT
	return 0;
}
#endif
