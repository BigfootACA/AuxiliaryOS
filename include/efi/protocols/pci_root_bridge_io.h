/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_WRAPPER_PCI_ROOT_BRIDGE_IO_H
#define EFI_WRAPPER_PCI_ROOT_BRIDGE_IO_H
#include"pci_io.h"

typedef struct efi_pci_root_bridge_io_protocol efi_pci_root_bridge_io_protocol;
typedef void(efiapi*efi_pci_root_unused)(void);
struct efi_pci_root_bridge_io_protocol{
	efi_handle parent;
	efi_pci_root_unused poll_mem,poll_io;
	struct{efi_pci_root_unused read,write;}mem,io,pci;
	efi_pci_root_unused copy_mem,map,unmap,allocate_buffer,free_buffer;
	efi_status(efiapi*flush)(efi_pci_root_bridge_io_protocol*this);
	efi_pci_root_unused get_attributes,set_attributes;
	efi_status(efiapi*configuration)(efi_pci_root_bridge_io_protocol*this,void**resources);
	uint32_t segment;
};
#endif
