/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "gic-its-table-test"
#include"../../drivers/soc/intc/gic-v3-its/gic-v3-its-internal.h"
#include<kernel/tests/selftest.h>

static int its_table_selftest(void){
	static const struct{
		unsigned bits,entry;
		size_t page,bytes;
		uint64_t entries;
	}cases[]={
		{16,8,SIZE_64KB,SIZE_512KB,65536},
		{20,8,SIZE_64KB,SIZE_8MB,1048576},
		{20,16,SIZE_64KB,SIZE_16MB,1048576},
		{20,8,SIZE_4KB,SIZE_1MB,131072},
		{32,8,SIZE_64KB,SIZE_16MB,2097152},
	};
	gic_its its={.device_bits=20,.event_bits=16,.device_limit=65536,.cmd_write=0x200};
	unsigned checks=0,irq=0;
	uint64_t address=0,limit;
	uint32_t message=0;
	size_t size;
	bool retained=true;
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);return EIO;}}while(0)
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		check(!its_device_table_layout(cases[i].bits,cases[i].entry,cases[i].page,&size,&limit));
		check(size==cases[i].bytes&&limit==cases[i].entries);
	}
	check(its_msi_ops.alloc_checked(&its,0xe0100,&irq,&address,&message,&retained)==ERANGE&&
		!retained&&!irq&&!address&&!message&&its.cmd_write==0x200&&!its.devices&&!its.msi_groups);
	retained=true;
	check(its_msi_ops.alloc_aligned_checked(&its,65536,16,&irq,&address,&message,&retained)==ERANGE&&
		!retained&&its.cmd_write==0x200);
	check(!its_device_table_layout(20,8,SIZE_64KB,&size,&limit)&&limit>0xe0100);
	check(its_device_table_layout(33,8,SIZE_64KB,&size,&limit)==EINVAL);
	check(its_device_table_layout(20,0,SIZE_64KB,&size,&limit)==EINVAL);
	check(its_device_table_layout(20,8,12288,&size,&limit)==EINVAL);
	{
		uint64_t registers[(GITS_CREADR+sizeof(uint64_t))/sizeof(uint64_t)]={0};
		its.base=registers;
		mmio_write64((uint8_t*)its.base+GITS_CREADR,0x180);
		check(!its_wait_queue(&its,0x100,0x140));
		mmio_write64((uint8_t*)its.base+GITS_CREADR,0x40);
		check(!its_wait_queue(&its,GITS_CMDQ_SIZE-0x40,0x20));
		mmio_write64((uint8_t*)its.base+GITS_CREADR,0x140);
		check(!its_wait_queue(&its,0x100,0x140));
		mmio_write64((uint8_t*)its.base+GITS_CREADR,0x120);
		check(its_wait_queue(&its,0x100,0x140)==ETIMEDOUT);
		mmio_write64((uint8_t*)its.base+GITS_CREADR,0x121);
		check(its_wait_queue(&its,0x101,0x140)==ETIMEDOUT);
	}
	log_info("GIC ITS table self-test: %u checks passed",checks);
	#undef check
	return 0;
}

REGISTER_DRIVER_SELFTEST(gic_its_table,"gic-its-table","GIC ITS DeviceID table capacity",its_table_selftest,SELFTEST_DEFAULT);
