/* SPDX-License-Identifier: GPL-2.0 */
/* Endpoint memory window allocation for EPC controllers. */
#define TAG "pci-epc"
#include<errno.h>
#include<limits.h>
#include<kernel/pci/epc.h>
#include<kernel/core/log.h>

int pci_epc_mem_add_window(pci_epc*epc,uint64_t phys,size_t size,size_t page_size){
	pci_epc_mem_window*window;
	if(!epc||!epc->registered||!phys||!size||!page_size||
		(size%page_size)||(phys%page_size)||epc->window_count>=PCI_EPC_MAX_WINDOWS||
		size/page_size>64U)return EINVAL;
	window=&epc->windows[epc->window_count++];
	*window=(pci_epc_mem_window){.phys=phys,.size=size,.page_size=page_size};
	return 0;
}

int pci_epc_mem_alloc(pci_epc*epc,unsigned window,size_t size,uint64_t*phys){
	pci_epc_mem_window*w;
	unsigned total,pages,i;
	uint64_t mask;
	if(!epc||!phys||window>=epc->window_count||!size)return EINVAL;
	w=&epc->windows[window];
	if(size%w->page_size)return EINVAL;
	pages=size/w->page_size;
	total=w->size/w->page_size;
	if(!pages||pages>total||pages>64U)return ERANGE;
	mask=pages==64U?UINT64_MAX:UINT64_MAX>>(64U-pages);
	for(i=0;i+pages<=total;i++){
		uint64_t bits=mask<<i;
		if(w->used&bits)continue;
		w->used|=bits;
		*phys=w->phys+(uint64_t)i*w->page_size;
		return 0;
	}
	return ENOSPC;
}

int pci_epc_mem_free(pci_epc*epc,unsigned window,uint64_t phys,size_t size){
	pci_epc_mem_window*w;
	unsigned pages,i;
	uint64_t mask;
	if(!epc||window>=epc->window_count||!size)return EINVAL;
	w=&epc->windows[window];
	if(size%w->page_size||phys<w->phys||phys>w->phys+w->size-size)return EINVAL;
	i=(unsigned)((phys-w->phys)/w->page_size);
	if((phys-w->phys)%w->page_size)return EINVAL;
	pages=size/w->page_size;
	if(!pages||pages>64U||i+pages>w->size/w->page_size)return ERANGE;
	mask=(pages==64U?UINT64_MAX:UINT64_MAX>>(64U-pages))<<i;
	if((w->used&mask)!=mask)return ENOENT;
	w->used&=~mask;
	return 0;
}
