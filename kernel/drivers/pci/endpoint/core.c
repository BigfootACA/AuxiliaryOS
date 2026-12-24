/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "pci-epc"
#include<errno.h>
#include<limits.h>
#include<string.h>
#include<kernel/pci/epc.h>
#include<kernel/core/log.h>

static mutex pci_epc_lock=mutex_initiator("pci-epc");
static pci_epc*pci_epcs;

static bool epc_function_valid(pci_epc*epc,uint8_t function){
	return epc&&epc->registered&&function<epc->max_functions;
}

int pci_epc_register(pci_epc*epc){
	pci_epc*it;
	if(!epc||!epc->name||!*epc->name||!epc->ops||!epc->ops->set_bar||
		!epc->max_functions||epc->max_functions>PCI_EPC_MAX_FUNCTIONS||
		!epc->num_bars||epc->num_bars>PCI_EPC_MAX_BARS)return EINVAL;
	mutex_lock_uninterruptible(&pci_epc_lock);
	for(it=pci_epcs;it&&strcmp(it->name,epc->name);it=it->next);
	if(it){
		mutex_unlock(&pci_epc_lock);
		return EEXIST;
	}
	epc->refcount=1;
	epc->next=pci_epcs;
	pci_epcs=epc;
	epc->registered=true;
	mutex_unlock(&pci_epc_lock);
	return 0;
}

int pci_epc_unregister(pci_epc*epc){
	pci_epc**at;
	if(!epc)return EINVAL;
	mutex_lock_uninterruptible(&pci_epc_lock);
	for(at=&pci_epcs;*at&&*at!=epc;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&pci_epc_lock);
		return ENOENT;
	}
	if(epc->refcount>1||epc->started){
		mutex_unlock(&pci_epc_lock);
		return EBUSY;
	}
	*at=epc->next;
	epc->next=NULL;
	epc->registered=false;
	mutex_unlock(&pci_epc_lock);
	return 0;
}

pci_epc*pci_epc_get(const char*name){
	pci_epc*epc;
	if(!name)return NULL;
	mutex_lock_uninterruptible(&pci_epc_lock);
	for(epc=pci_epcs;epc&&strcmp(epc->name,name);epc=epc->next);
	if(epc)epc->refcount++;
	mutex_unlock(&pci_epc_lock);
	return epc;
}

void pci_epc_put(pci_epc*epc){
	if(!epc)return;
	mutex_lock_uninterruptible(&pci_epc_lock);
	if(epc->refcount)epc->refcount--;
	mutex_unlock(&pci_epc_lock);
}

int pci_epc_start(pci_epc*epc){
	int r;
	if(!epc||!epc->registered)return EINVAL;
	if(epc->started)return EBUSY;
	if(!epc->ops->start)return ENOTSUP;
	if((r=epc->ops->start(epc)))return r;
	epc->started=true;
	return 0;
}

int pci_epc_stop(pci_epc*epc){
	if(!epc||!epc->registered||!epc->started)return EINVAL;
	if(epc->ops->stop)epc->ops->stop(epc);
	epc->started=false;
	return 0;
}

int pci_epc_set_bar(pci_epc*epc,uint8_t function,unsigned bar,
	uint64_t addr,size_t size,unsigned flags){
	unsigned allowed;
	if(!epc_function_valid(epc,function)||bar>=epc->num_bars||!size||
		!addr||(flags&~(PCI_EPC_BAR_IO|PCI_EPC_BAR_MEM|PCI_EPC_BAR_64BIT|
		PCI_EPC_BAR_PREFETCH)))return EINVAL;
	allowed=epc->bar_flags[bar]?:PCI_EPC_BAR_MEM;
	if(!(flags&allowed)||((flags&PCI_EPC_BAR_IO)&&(flags&PCI_EPC_BAR_64BIT)))
		return EINVAL;
	if((size&(size-1))||(addr&(size-1)))return EINVAL;
	if((flags&PCI_EPC_BAR_64BIT)&&bar+1U>=epc->num_bars)return ERANGE;
	return epc->ops->set_bar(epc,function,bar,addr,size,flags);
}

int pci_epc_map_addr(pci_epc*epc,uint8_t function,uint64_t addr,
	uint64_t pci_addr,size_t size){
	if(!epc_function_valid(epc,function)||!epc->ops->map_addr||!addr||!pci_addr||!size)
		return EINVAL;
	return epc->ops->map_addr(epc,function,addr,pci_addr,size);
}

int pci_epc_unmap_addr(pci_epc*epc,uint8_t function,uint64_t addr){
	if(!epc_function_valid(epc,function)||!epc->ops->unmap_addr||!addr)return EINVAL;
	return epc->ops->unmap_addr(epc,function,addr);
}

int pci_epc_raise_irq(pci_epc*epc,uint8_t function,
	enum pci_epc_irq_type type,uint16_t vector){
	if(!epc_function_valid(epc,function)||!epc->ops->raise_irq)return EINVAL;
	if(type!=PCI_EPC_IRQ_LEGACY&&type!=PCI_EPC_IRQ_MSI&&type!=PCI_EPC_IRQ_MSIX)
		return EINVAL;
	return epc->ops->raise_irq(epc,function,type,vector);
}
