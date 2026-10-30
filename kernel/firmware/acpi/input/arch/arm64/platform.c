/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../private.h"
#include"private.h"
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/cpu.h>

static device*serial_device;

static device*acpi_device_create(
	const char*driver_id,const char*id,const char*hid,uint64_t uid,void*data
){
	const driver*driver=driver_find_by_id(driver_id);
	if(!driver)return NULL;
	device*dev=device_create_by_driver(driver);
	if(!dev)return NULL;
	acpi_device*acpi=zalloc(sizeof(*acpi));
	if(!acpi)return NULL;
	acpi->hid=hid,acpi->uid=uid,acpi->data=data;
	dev->acpi=acpi;
	dev->features.physical_resources=true;
	strlcpy(dev->id,id,sizeof(dev->id));
	return dev;
}

static int acpi_device_resource(device*dev,uint64_t base,uint64_t length){
	if(!base||!length||base>UINTPTR_MAX||length>UINTPTR_MAX-base)return EOVERFLOW;
	if(!device_mem_add(dev,(uintptr_t)base,(uintn_t)length))return errno?:ENOMEM;
	return 0;
}

static int create_gic(const struct acpi_arm64_madt*madt){
	device*gic=acpi_device_create("arm-gic-v3","gic-acpi",NULL,0,NULL);
	if(!gic)return ENODEV;
	int error=acpi_device_resource(gic,madt->distributor,madt->distributor_length);
	if(error)return error;
	for(unsigned i=0;i<madt->redistributor_count;i++){
		error=acpi_device_resource(gic,madt->redistributor[i].base,madt->redistributor[i].length);
		if(error)return error;
	}
	if((error=device_register(drv_system,gic)))return error;
	for(unsigned i=0;i<madt->its_count;i++){
		device*its=acpi_device_create("gic-v3-its","gic-its-acpi",NULL,i+1,NULL);
		if(!its)return ENODEV;
		if((error=acpi_device_resource(its,madt->its[i].base,madt->its[i].length)))return error;
		if((error=device_register(gic,its)))return error;
	}
	return 0;
}

static int create_psci(void){
	bool compliant=false,use_hvc=false;
	if(acpi_psci_config(&compliant,&use_hvc)||!compliant)return ENOTSUP;
	device*dev=acpi_device_create("arm-psci","psci-acpi",NULL,0,NULL);
	if(!dev)return ENODEV;
	return device_register(drv_system,dev);
}

static int create_timer(void){
	const struct acpi_timer_info*info=NULL;
	if(acpi_timer_firmware(&info))return ENOENT;
	device*dev=acpi_device_create("arm-arch-timer","timer-acpi",NULL,0,(void*)info);
	if(!dev)return ENODEV;
	return device_register(drv_system,dev);
}

static int create_serial(void){
	const struct acpi_serial_info*info=NULL;
	if(acpi_serial_console(&info))return ENOENT;
	switch(info->interface_type){
		case 0x03:
		case 0x0d:
		case 0x0e:break;
		default:return ENOTSUP;
	}
	device*dev=acpi_device_create("arm-pl01x","serial-acpi","ARMH0011",0,(void*)info);
	if(!dev)return ENODEV;
	int error=acpi_device_resource(dev,info->uart.address,0x1000);
	if(error)return error;
	serial_device=dev;
	return 0;
}

device*acpi_serial_device(void){
	return serial_device;
}

int acpi_platform_create(void){
	const struct acpi_arm64_madt*madt=acpi_arm64_madt_info();
	if(!madt->has_distributor||!madt->cpu_count)return EINVAL;
	if(!madt->redistributor_count)return EINVAL;
	int error=create_gic(madt);
	if(error)return error;
	if((error=create_psci()))return error;
	if((error=create_timer()))return error;
	if((error=create_serial()))return error;
	log_info("ACPI platform: %u CPUs, %u redistributor ranges, %u ITS",
		madt->cpu_count,madt->redistributor_count,madt->its_count);
	return 0;
}

int acpi_platform_probe_cpus(void){
	const struct acpi_arm64_madt*madt=acpi_arm64_madt_info();
	uint64_t boot=cpu_get_number();
	bool found_boot=false;
	for(unsigned i=0;i<madt->cpu_count;i++){
		const struct acpi_madt_cpu*entry=&madt->cpu[i];
		if(!(entry->flags&1))continue;
		if(entry->mpidr==boot){
			found_boot=true;
			continue;
		}
		cpu*processor=cpu_get_by_id(entry->mpidr,cpus_virt_map);
		if(!processor&&!(processor=cpus_alloc_cpu(entry->mpidr)))return errno?:ENOMEM;
		strlcpy(processor->ops,"psci",sizeof(processor->ops));
		if(!processor->stack_virt_mem&&cpu_alloc_stack(processor,KERNEL_STACK_SIZE)!=0){
			processor->status=CPU_FAILED;
			return errno?:ENOMEM;
		}
		log_verbose("found ACPI cpu UID %u with MPIDR 0x%010"FMT_H64,entry->uid,entry->mpidr);
	}
	if(!found_boot){
		log_error("ACPI MADT has no enabled entry for boot CPU MPIDR 0x%010"FMT_H64,boot);
		return ENOENT;
	}
	return 0;
}
