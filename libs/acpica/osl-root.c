/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<defines.h>

static ACPI_PHYSICAL_ADDRESS acpi_os_root;

void AcpiOsSetRootPointer(ACPI_PHYSICAL_ADDRESS root){
	__atomic_store_n(&acpi_os_root,root,__ATOMIC_RELEASE);
}

ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void){
	return __atomic_load_n(&acpi_os_root,__ATOMIC_ACQUIRE);
}

ACPI_STATUS AcpiOsPredefinedOverride(
	const ACPI_PREDEFINED_NAMES*init,ACPI_STRING*new_value
){
	(void)init;
	if(new_value)*new_value=NULL;
	return AE_OK;
}

ACPI_STATUS AcpiOsTableOverride(
	ACPI_TABLE_HEADER*existing,ACPI_TABLE_HEADER**new_table
){
	(void)existing;
	if(new_table)*new_table=NULL;
	return AE_OK;
}

ACPI_STATUS AcpiOsPhysicalTableOverride(
	ACPI_TABLE_HEADER*existing,ACPI_PHYSICAL_ADDRESS*new_address,
	UINT32*new_length
){
	(void)existing;
	if(new_address)*new_address=0;
	if(new_length)*new_length=0;
	return AE_OK;
}
