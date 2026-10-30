/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>
#include<acpica/osl.h>
#include<kernel/mm/mmio.h>
#ifdef __x86_64__
#include<arch/x86_64/platform.h>
#endif

static ACPI_STATUS acpi_os_read_memory(
	ACPI_PHYSICAL_ADDRESS address,UINT64*value,UINT32 width
){
	void*mapping;
	if(!value)return AE_BAD_PARAMETER;
	if(width!=8&&width!=16&&width!=32&&width!=64)return AE_BAD_PARAMETER;
	if(!(mapping=AcpiOsMapMemory(address,width/8)))return AE_BAD_ADDRESS;
	switch(width){
		case 8:*value=mmio_read8(mapping);break;
		case 16:*value=mmio_read16(mapping);break;
		case 32:*value=mmio_read32(mapping);break;
		default:*value=mmio_read64(mapping);break;
	}
	AcpiOsUnmapMemory(mapping,width/8);
	return AE_OK;
}

static ACPI_STATUS acpi_os_write_memory(
	ACPI_PHYSICAL_ADDRESS address,UINT64 value,UINT32 width
){
	void*mapping;
	if(width!=8&&width!=16&&width!=32&&width!=64)return AE_BAD_PARAMETER;
	if(!(mapping=AcpiOsMapMemory(address,width/8)))return AE_BAD_ADDRESS;
	switch(width){
		case 8:mmio_write8(mapping,value);break;
		case 16:mmio_write16(mapping,value);break;
		case 32:mmio_write32(mapping,value);break;
		default:mmio_write64(mapping,value);break;
	}
	AcpiOsUnmapMemory(mapping,width/8);
	return AE_OK;
}

ACPI_STATUS AcpiOsReadMemory(
	ACPI_PHYSICAL_ADDRESS address,UINT64*value,UINT32 width
){
	return acpi_os_read_memory(address,value,width);
}

ACPI_STATUS AcpiOsWriteMemory(
	ACPI_PHYSICAL_ADDRESS address,UINT64 value,UINT32 width
){
	return acpi_os_write_memory(address,value,width);
}

ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS address,UINT32*value,UINT32 width){
#ifdef __x86_64__
	if(!value||address>UINT16_MAX)return AE_BAD_PARAMETER;
	switch(width){
		case 8:*value=x86_in8(address);break;
		case 16:*value=x86_in16(address);break;
		default:return AE_BAD_PARAMETER;
	}
	return AE_OK;
#else
	(void)address;
	(void)value;
	(void)width;
	return AE_NOT_IMPLEMENTED;
#endif
}

ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS address,UINT32 value,UINT32 width){
#ifdef __x86_64__
	if(address>UINT16_MAX)return AE_BAD_PARAMETER;
	switch(width){
		case 8:x86_out8(address,value);break;
		case 16:x86_out16(address,value);break;
		default:return AE_BAD_PARAMETER;
	}
	return AE_OK;
#else
	(void)address;
	(void)value;
	(void)width;
	return AE_NOT_IMPLEMENTED;
#endif
}

static acpi_os_pci_read_config acpi_os_pci_read;
static acpi_os_pci_write_config acpi_os_pci_write;

void AcpiOsSetPciConfigurationAccess(
	acpi_os_pci_read_config read,acpi_os_pci_write_config write
){
	acpi_os_pci_read=read;
	acpi_os_pci_write=write;
}

ACPI_STATUS AcpiOsReadPciConfiguration(
	ACPI_PCI_ID*id,UINT32 reg,UINT64*value,UINT32 width
){
	if(!id||!value)return AE_BAD_PARAMETER;
	if(!acpi_os_pci_read)return AE_NOT_IMPLEMENTED;
	return acpi_os_pci_read(id,reg,value,width);
}

ACPI_STATUS AcpiOsWritePciConfiguration(
	ACPI_PCI_ID*id,UINT32 reg,UINT64 value,UINT32 width
){
	if(!id)return AE_BAD_PARAMETER;
	if(!acpi_os_pci_write)return AE_NOT_IMPLEMENTED;
	return acpi_os_pci_write(id,reg,value,width);
}
