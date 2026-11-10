/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../include/kernel/pci/handoff.h"
#include<stdio.h>
#include<string.h>
#include<assert.h>

static struct endpoint{
	unsigned bus,devfn,header;
	uint16_t command,control;
	bool fail;
}devices[]={
	{0,0,1,7,0x10,false},{0,8,0x80,7,0x10,false},{0,9,0,7,0x10,false},
	{1,0,1,7,0x10,false},{2,0,0,7,0x10,false},
};
static unsigned writes,posted,completed,pending,waits,fences;
static bool timeout,extra_vc,malformed;
static unsigned vc_id=2;

static struct endpoint*find(unsigned bus,unsigned devfn){
	for(unsigned i=0;i<sizeof(devices)/sizeof(*devices);i++)
		if(devices[i].bus==bus&&devices[i].devfn==devfn)return &devices[i];
	return NULL;
}

static uint32_t read_config(void*context,unsigned bus,unsigned devfn,unsigned reg,unsigned size){
	(void)context;(void)size;
	struct endpoint*d=find(bus,devfn);
	if(!d)return UINT16_MAX;
	if(reg==0){
		/* The endpoint read fences TC0 only after device work has finished. */
		if(bus==2&&!pending){completed+=posted;posted=0;fences++;}
		return 0x1234;
	}
	if(reg==4)return d->command;
	if(reg==6)return 0x10;
	if(reg==0x34)return 0x40;
	if(reg==0x40)return 0x10;
	if(reg==0x48)return d->control;
	if(reg==0x4a)return pending?0x20:0;
	if(reg==0x0e)return d->header;
	if(reg==0x100)return malformed?UINT32_MAX:vc_id|0x10000;
	if(reg==0x104)return 1;
	if(reg==0x114)return 0x80000000;
	if(reg==0x120)return bus==1&&extra_vc?0x81000000:0;
	return 0;
}

static bool delay(void*context,unsigned microseconds){
	(void)context;assert(microseconds==10000);
	waits++;
	if(!timeout&&pending)pending--;
	return true;
}

static void write_config(void*context,unsigned bus,unsigned devfn,unsigned reg,uint16_t value){
	(void)context;
	struct endpoint*d=find(bus,devfn);
	writes++;
	if(!d->fail){if(reg==4)d->command=value;else if(reg==0x48)d->control=value;else assert(false);}
}

static void stop(pci_handoff*h){
	for(unsigned bus=h->first;bus<=h->last;bus++)(void)pci_handoff_stop_bus(h,bus);
}
static void fence(pci_handoff*h){
	for(unsigned bus=h->first;bus<=h->last;bus++)pci_handoff_fence_bus(h,bus);
}

static void exit_boot_callback(void){
	devices[4].command|=4;
	posted=3;pending=3;
	devices[4].command&=~4;
}

int main(void){
	pci_handoff h={.first=0,.last=2,.read=read_config,.write=write_config,.delay=delay};
	stop(&h);fence(&h);
	assert(!h.failures&&h.count==5&&h.active==5&&writes==10);
	for(unsigned i=0;i<5;i++)assert(devices[i].command==3&&devices[i].control==0);
	exit_boot_callback();
	assert(!(devices[4].command&4)&&posted==3);
	h.count=h.active=0;fences=0;
	stop(&h);fence(&h);
	assert(!h.failures&&!pending&&!posted&&completed==3&&waits==3&&fences);
	for(vc_id=2;vc_id<=9;vc_id++){
		if(vc_id!=2&&vc_id!=8&&vc_id!=9)continue;
		extra_vc=true;h.failures=0;fence(&h);assert(h.failures&PCI_HANDOFF_VC);
	}
	extra_vc=false;pending=1;timeout=true;waits=0;h.failures=0;
	fence(&h);assert((h.failures&PCI_HANDOFF_PENDING)&&waits==300);
	pending=0;timeout=false;malformed=true;h.failures=0;
	fence(&h);assert(h.failures&PCI_HANDOFF_CONFIG);
	malformed=false;devices[0].command=7;devices[0].fail=true;devices[4].command=7;h.failures=0;
	stop(&h);assert((h.failures&PCI_HANDOFF_CONFIG)&&devices[4].command==3);
	puts("PCI DMA handoff: passed (transient EBS callback, nested TC0 fence, VC/MFVC/VC9, TP timeout, continued shutdown)");
	return 0;
}
