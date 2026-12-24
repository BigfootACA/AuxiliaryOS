/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "pci-epf"
#include<errno.h>
#include<string.h>
#include<kernel/pci/epf.h>
#include<kernel/core/log.h>

static mutex pci_epf_lock=mutex_initiator("pci-epf");
static pci_epf*pci_epfs;

int pci_epf_register(pci_epf*epf){
	pci_epf*it;
	if(!epf||!epf->name||!*epf->name)return EINVAL;
	mutex_lock_uninterruptible(&pci_epf_lock);
	if(epf->registered){
		mutex_unlock(&pci_epf_lock);
		return EEXIST;
	}
	for(it=pci_epfs;it&&strcmp(it->name,epf->name);it=it->next);
	if(it){
		mutex_unlock(&pci_epf_lock);
		return EEXIST;
	}
	epf->next=pci_epfs;
	pci_epfs=epf;
	epf->registered=true;
	mutex_unlock(&pci_epf_lock);
	return 0;
}

int pci_epf_unregister(pci_epf*epf){
	pci_epf**at;
	if(!epf)return EINVAL;
	mutex_lock_uninterruptible(&pci_epf_lock);
	for(at=&pci_epfs;*at&&*at!=epf;at=&(*at)->next);
	if(!*at){
		mutex_unlock(&pci_epf_lock);
		return ENOENT;
	}
	if(epf->bound||epf->started){
		mutex_unlock(&pci_epf_lock);
		return EBUSY;
	}
	*at=epf->next;
	epf->next=NULL;
	epf->registered=false;
	mutex_unlock(&pci_epf_lock);
	return 0;
}

int pci_epf_bind(pci_epf*epf,pci_epc*epc){
	int r;
	if(!epf||!epf->registered||epf->bound||!epc||!epc->registered)return EINVAL;
	if(!epc->max_functions)return ENOSPC;
	epf->function=0;
	epf->epc=epc;
	if(epf->ops&&epf->ops->bind&&(r=epf->ops->bind(epf,epc))){
		epf->epc=NULL;
		return r;
	}
	epf->bound=true;
	return 0;
}

int pci_epf_unbind(pci_epf*epf){
	if(!epf||!epf->registered||!epf->bound)return EINVAL;
	if(epf->started)return EBUSY;
	for(unsigned i=0;i<PCI_EPC_MAX_BARS;i++)if(epf->bar_size[i])return EBUSY;
	if(epf->ops&&epf->ops->unbind)epf->ops->unbind(epf);
	epf->epc=NULL;
	epf->bound=false;
	return 0;
}

int pci_epf_start(pci_epf*epf){
	int r;
	if(!epf||!epf->bound||!epf->epc)return EINVAL;
	if(epf->started)return EBUSY;
	if(epf->ops&&epf->ops->start&&(r=epf->ops->start(epf)))return r;
	if((r=pci_epc_start(epf->epc)))return r;
	epf->started=true;
	return 0;
}

int pci_epf_stop(pci_epf*epf){
	if(!epf||!epf->bound||!epf->started)return EINVAL;
	if(epf->ops&&epf->ops->stop)epf->ops->stop(epf);
	pci_epc_stop(epf->epc);
	epf->started=false;
	return 0;
}

int pci_epf_set_bar(pci_epf*epf,unsigned bar,uint64_t addr,size_t size,unsigned flags){
	int r;
	if(!epf||!epf->bound||epf->started||bar>=epf->epc->num_bars||epf->bar_size[bar])
		return EINVAL;
	if((r=pci_epc_set_bar(epf->epc,epf->function,bar,addr,size,flags)))return r;
	epf->bar_size[bar]=size;
	epf->bar_flags[bar]=flags;
	return 0;
}

int pci_epf_clear_bar(pci_epf*epf,unsigned bar){
	if(!epf||!epf->bound||epf->started||bar>=epf->epc->num_bars||!epf->bar_size[bar])
		return EINVAL;
	epf->bar_size[bar]=0;
	epf->bar_flags[bar]=0;
	return 0;
}
