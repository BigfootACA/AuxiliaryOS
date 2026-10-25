/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/firmware/acpi-dt.h>
#ifndef ACPI_DT_HOST
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/page.h>
#include<kernel/soc/qcom/smem.h>

#define SMEM_HOST_ANY UINT32_MAX
#define SMEM_HW_SW_BUILD_ID 137
#define SOCINFO_VERSION_OFFSET 8
#define SOCINFO_FORMAT_FAMILY 12U
#define SOCINFO_FAMILY_OFFSET 108

static int socinfo_address(void*context,uint64_t*address){
	(void)context;
	size_t size=0;
	void*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo)return ENOENT;
	*address=qcom_smem_virt_to_phys(socinfo);
	return *address?0:ENOENT;
}

static int chip_version(void*context,uint32_t*version){
	(void)context;
	size_t size=0;
	const uint8_t*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo||size<SOCINFO_VERSION_OFFSET+sizeof(*version))return ENOENT;
	memcpy(version,socinfo+SOCINFO_VERSION_OFFSET,sizeof(*version));
	return 0;
}

static int chip_family(void*context,uint32_t*family){
	(void)context;
	size_t size=0;
	uint32_t format;
	const uint8_t*socinfo=qcom_smem_is_available()?qcom_smem_get(SMEM_HOST_ANY,SMEM_HW_SW_BUILD_ID,&size):NULL;
	if(!socinfo||size<SOCINFO_FAMILY_OFFSET+sizeof(*family))return ENOENT;
	memcpy(&format,socinfo,sizeof(format));
	if(format<SOCINFO_FORMAT_FAMILY)return ENOENT;
	memcpy(family,socinfo+SOCINFO_FAMILY_OFFSET,sizeof(*family));
	return 0;
}

#define SHARED_IMEM_SM8750 UINT64_C(0x14680000)
#define SHARED_IMEM_MAGIC 0xC1F8DB40U
#define SHARED_IMEM_VERSION 4U
#define SHARED_IMEM_VERSION_OFFSET 4
#define SHARED_IMEM_BOOT_DEVICE_OFFSET 80

static int boot_device(void*context,uint32_t*flash){
	(void)context;
	if(fdt_node_check_compatible(fdt_virt_address,0,"qcom,sm8750"))return ENOENT;
	uintn_t virt=mm_map_kernel_phy_mem(SHARED_IMEM_SM8750,PAGE_SIZE,MEM_MMIO,(memory_map_flags){.num=MEM_FLAG_RO});
	if(!virt)return ENOMEM;
	const volatile uint32_t*cookie=(const volatile uint32_t*)virt;
	int error=ENOENT;
	if(cookie[0]==SHARED_IMEM_MAGIC&&cookie[SHARED_IMEM_VERSION_OFFSET/4]>=SHARED_IMEM_VERSION){
		*flash=cookie[SHARED_IMEM_BOOT_DEVICE_OFFSET/4];
		error=0;
	}
	mm_unmap_virt(virt,PAGE_SIZE);
	return error;
}

void qcom_smem_acpi_services(acpi_dt_services*services){
	services->socinfo=socinfo_address;
	services->chip_version=chip_version;
	services->chip_family=chip_family;
	services->boot_device=boot_device;
}
#endif
