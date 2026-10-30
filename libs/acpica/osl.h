/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef LIBS_ACPICA_OSL_H
#define LIBS_ACPICA_OSL_H

#include<acpi.h>

typedef ACPI_STATUS(*acpi_os_pci_read_config)(
	ACPI_PCI_ID*id,UINT32 reg,UINT64*value,UINT32 width
);
typedef ACPI_STATUS(*acpi_os_pci_write_config)(
	ACPI_PCI_ID*id,UINT32 reg,UINT64 value,UINT32 width
);

extern void AcpiOsSetPciConfigurationAccess(
	acpi_os_pci_read_config read,acpi_os_pci_write_config write
);
extern void AcpiOsSetRootPointer(ACPI_PHYSICAL_ADDRESS root);

#endif
