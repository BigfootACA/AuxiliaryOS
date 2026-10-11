/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_PCI_INTERNAL_H
#define _KERNEL_DRIVERS_PCI_INTERNAL_H

#include<kernel/pci/pci.h>

extern int pci_scan_host(pci_host_bridge*host);
extern int pci_scan_cleanup(pci_host_bridge*host);
extern int pci_probe_bars(pci_dev*dev);
extern int pci_assign_resources(pci_host_bridge*host);
extern void pci_program_bridges(pci_host_bridge*host);
extern int pci_of_map_irq(pci_dev*dev);
extern void pci_publish_device(pci_dev*dev);
extern void pci_unpublish_device(pci_dev*dev);
extern void pci_bind_device(pci_dev*dev);
extern void pci_bind_all(pci_driver*driver);
extern int pci_quiesce_bound_device(pci_dev*dev);
extern void pci_release_bound_device(pci_dev*dev);
extern int pci_handoff_snapshot(pci_dev**out,size_t capacity,size_t*count);
#endif
