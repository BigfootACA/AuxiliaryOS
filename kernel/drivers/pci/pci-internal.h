/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_PCI_INTERNAL_H
#define _KERNEL_DRIVERS_PCI_INTERNAL_H

#include<kernel/pci.h>

extern int pci_scan_host(pci_host_bridge*host);
extern void pci_scan_cleanup(pci_host_bridge*host);
extern int pci_probe_bars(pci_dev*dev);
extern int pci_assign_resources(pci_host_bridge*host);
extern void pci_program_bridges(pci_host_bridge*host);
extern int pci_of_map_irq(pci_dev*dev);
extern void pci_publish_device(pci_dev*dev);
extern void pci_unpublish_device(pci_dev*dev);
extern void pci_bind_device(pci_dev*dev);
extern void pci_bind_all(pci_driver*driver);
extern int brcmstb_pcie_selftest(void);
extern int pci_generic_host_selftest(void);
extern void pci_run_selftest(void);
#endif
