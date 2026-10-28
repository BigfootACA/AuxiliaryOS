/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_PCI_EPF_H
#define _KERNEL_PCI_EPF_H

#include<kernel/pci/epc.h>

typedef struct pci_epf pci_epf;
typedef struct pci_epf_ops pci_epf_ops;

struct pci_epf_ops{
	int(*bind)(pci_epf*epf,pci_epc*epc);
	void(*unbind)(pci_epf*epf);
	int(*start)(pci_epf*epf);
	void(*stop)(pci_epf*epf);
};

struct pci_epf{
	const char*name;
	const pci_epf_ops*ops;
	void*private;
	pci_epc*epc;
	uint8_t function;
	size_t bar_size[PCI_EPC_MAX_BARS];
	unsigned bar_flags[PCI_EPC_MAX_BARS];
	pci_epf*next;
	bool registered;
	bool bound;
	bool started;
};

extern int pci_epf_register(pci_epf*epf);
extern int pci_epf_unregister(pci_epf*epf);
extern int pci_epf_bind(pci_epf*epf,pci_epc*epc);
extern int pci_epf_unbind(pci_epf*epf);
extern int pci_epf_start(pci_epf*epf);
extern int pci_epf_stop(pci_epf*epf);
extern int pci_epf_set_bar(pci_epf*epf,unsigned bar,uint64_t addr,
	size_t size,unsigned flags);
extern int pci_epf_clear_bar(pci_epf*epf,unsigned bar);

#endif
