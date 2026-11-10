/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef PCI_HANDOFF_H
#define PCI_HANDOFF_H
#include<stdbool.h>
#include<stdint.h>

#define PCI_HANDOFF_COVERAGE 1U
#define PCI_HANDOFF_CONFIG 2U
#define PCI_HANDOFF_VC 4U
#define PCI_HANDOFF_PENDING 8U
#define PCI_HANDOFF_DRIVER 16U

typedef struct pci_handoff{
	void*context;
	uint32_t(*read)(void*context,unsigned bus,unsigned devfn,unsigned reg,unsigned size);
	void(*write)(void*context,unsigned bus,unsigned devfn,unsigned reg,uint16_t value);
	bool(*delay)(void*context,unsigned microseconds);
	unsigned first,last,count,active,failures;
}pci_handoff;

static inline unsigned pci_handoff_cap(pci_handoff*h,unsigned bus,unsigned devfn){
	uint16_t status=h->read(h->context,bus,devfn,6,2);
	if(status==UINT16_MAX)goto failed;
	if(!(status&0x10))return 0;
	unsigned cap=h->read(h->context,bus,devfn,0x34,1)&~3U;
	bool seen[256]={0};
	while(cap){
		if(cap<0x40||cap>0xfc||seen[cap])goto failed;
		seen[cap]=true;
		if(h->read(h->context,bus,devfn,cap,1)==0x10){
			if(cap>0xec)goto failed;
			return cap;
		}
		cap=h->read(h->context,bus,devfn,cap+1,1)&~3U;
	}
	return 0;
	failed:
	h->failures|=PCI_HANDOFF_CONFIG;
	return 0;
}

static inline void pci_handoff_vc(pci_handoff*h,unsigned bus,unsigned devfn){
	unsigned cap=0x100;
	bool seen[1024]={0};
	while(cap){
		if(cap<0x100||cap>0xffc||(cap&3)||seen[cap/4])goto failed;
		seen[cap/4]=true;
		uint32_t header=h->read(h->context,bus,devfn,cap,4);
		if(header==UINT32_MAX)goto failed;
		if(!header)return;
		unsigned id=header&0xffff;
		if(id==2||id==8||id==9){
			if(cap>0xfe8)goto failed;
			unsigned count=h->read(h->context,bus,devfn,cap+4,4)&7;
			if(cap+0x18+count*12>0x1000)goto failed;
			for(unsigned i=0;i<=count;i++){
				uint32_t control=h->read(h->context,bus,devfn,cap+0x14+i*12,4);
				if(control==UINT32_MAX)goto failed;
				if((control&0x80000000U)&&(i||(control&0x07000000)))h->failures|=PCI_HANDOFF_VC;
			}
		}
		cap=header>>20;
	}
	return;
	failed:
	h->failures|=PCI_HANDOFF_CONFIG;
}

static inline void pci_handoff_pending(pci_handoff*h,unsigned bus,unsigned devfn,unsigned cap){
	for(unsigned i=0;i<100;i++){
		uint16_t status=h->read(h->context,bus,devfn,cap+10,2);
		if(status==UINT16_MAX){h->failures|=PCI_HANDOFF_CONFIG;return;}
		if(!(status&0x20))return;
		if(!h->delay||!h->delay(h->context,10000))break;
	}
	h->failures|=PCI_HANDOFF_PENDING;
}

static inline bool pci_handoff_stop_bus(pci_handoff*h,unsigned bus){
	if(bus<h->first||bus>h->last)return false;
	for(unsigned devfn=0;devfn<256;devfn++){
		if(h->read(h->context,bus,devfn,0,2)==UINT16_MAX)continue;
		unsigned cap=pci_handoff_cap(h,bus,devfn);
		if(cap){
			uint16_t control=h->read(h->context,bus,devfn,cap+8,2);
			if(control==UINT16_MAX)h->failures|=PCI_HANDOFF_CONFIG;
			else if(control&0x10){
				h->write(h->context,bus,devfn,cap+8,control&~0x10);
				if(h->read(h->context,bus,devfn,cap+8,2)&0x10)h->failures|=PCI_HANDOFF_CONFIG;
			}
		}
		uint16_t command=h->read(h->context,bus,devfn,4,2);
		if(command==UINT16_MAX)h->failures|=PCI_HANDOFF_CONFIG;
		else if(command&4){
			h->write(h->context,bus,devfn,4,command&~4);
			if(h->read(h->context,bus,devfn,4,2)&4)h->failures|=PCI_HANDOFF_CONFIG;
			h->active++;
		}
		h->count++;
	}
	return !h->failures;
}

static inline void pci_handoff_fence_bus(pci_handoff*h,unsigned bus){
	for(unsigned devfn=0;devfn<256;devfn++){
		if(h->read(h->context,bus,devfn,0,2)==UINT16_MAX)continue;
		unsigned cap=pci_handoff_cap(h,bus,devfn);
		if(cap){
			pci_handoff_vc(h,bus,devfn);
			if(!(h->read(h->context,bus,devfn,0x0e,1)&0x7f))pci_handoff_pending(h,bus,devfn,cap);
		}
		/* TC0 best effort fence; other TCs on VC0 and in-flight RO remain. */
		if(h->read(h->context,bus,devfn,0,2)==UINT16_MAX)h->failures|=PCI_HANDOFF_CONFIG;
	}
}
#endif
