/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_PCI_EPC_H
#define _KERNEL_PCI_EPC_H

#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>

#define PCI_EPC_MAX_BARS 6U
#define PCI_EPC_MAX_FUNCTIONS 8U
#define PCI_EPC_MAX_WINDOWS 4U

typedef struct pci_epc pci_epc;
typedef struct pci_epc_ops pci_epc_ops;

enum pci_epc_bar_flags{
	PCI_EPC_BAR_IO = BIT(0),
	PCI_EPC_BAR_MEM = BIT(1),
	PCI_EPC_BAR_64BIT = BIT(2),
	PCI_EPC_BAR_PREFETCH = BIT(3),
};

enum pci_epc_irq_type{
	PCI_EPC_IRQ_LEGACY,
	PCI_EPC_IRQ_MSI,
	PCI_EPC_IRQ_MSIX,
};

struct pci_epc_ops{
	int(*set_bar)(pci_epc*epc,uint8_t function,unsigned bar,uint64_t addr,size_t size,unsigned flags);
	int(*map_addr)(pci_epc*epc,uint8_t function,uint64_t addr,uint64_t pci_addr,size_t size);
	int(*unmap_addr)(pci_epc*epc,uint8_t function,uint64_t addr);
	int(*raise_irq)(pci_epc*epc,uint8_t function,enum pci_epc_irq_type type,uint16_t vector);
	int(*start)(pci_epc*epc);
	void(*stop)(pci_epc*epc);
};

typedef struct pci_epc_mem_window{
	uint64_t phys;
	size_t size;
	size_t page_size;
	uint64_t used;
}pci_epc_mem_window;

struct pci_epc{
	const char*name;
	device*dev;
	const pci_epc_ops*ops;
	void*private;
	unsigned max_functions;
	unsigned num_bars;
	unsigned bar_flags[PCI_EPC_MAX_BARS];
	pci_epc_mem_window windows[PCI_EPC_MAX_WINDOWS];
	unsigned window_count;
	unsigned refcount;
	mutex lock;
	pci_epc*next;
	bool registered;
	bool started;
};

extern int pci_epc_register(pci_epc*epc);
extern int pci_epc_unregister(pci_epc*epc);
extern pci_epc*pci_epc_get(const char*name);
extern void pci_epc_put(pci_epc*epc);
extern int pci_epc_start(pci_epc*epc);
extern int pci_epc_stop(pci_epc*epc);
extern int pci_epc_set_bar(pci_epc*epc,uint8_t function,unsigned bar,
	uint64_t addr,size_t size,unsigned flags);
extern int pci_epc_map_addr(pci_epc*epc,uint8_t function,uint64_t addr,
	uint64_t pci_addr,size_t size);
extern int pci_epc_unmap_addr(pci_epc*epc,uint8_t function,uint64_t addr);
extern int pci_epc_raise_irq(pci_epc*epc,uint8_t function,
	enum pci_epc_irq_type type,uint16_t vector);
extern int pci_epc_mem_add_window(pci_epc*epc,uint64_t phys,size_t size,size_t page_size);
extern int pci_epc_mem_alloc(pci_epc*epc,unsigned window,size_t size,uint64_t*phys);
extern int pci_epc_mem_free(pci_epc*epc,unsigned window,uint64_t phys,size_t size);

#endif
