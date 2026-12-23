/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AHCI port engine and synchronous command slot
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/soc/dma.h>
#include<platform.h>
#include"ahci-internal.h"

#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
#define ahci_le16(v) __builtin_bswap16((uint16_t)(v))
#define ahci_le32(v) __builtin_bswap32((uint32_t)(v))
#else
#define ahci_le16(v) ((uint16_t)(v))
#define ahci_le32(v) ((uint32_t)(v))
#endif

static uint32_t port_read(ahci_port*p,unsigned reg){
	return mmio_read32(p->regs+reg);
}
static void port_write(ahci_port*p,unsigned reg,uint32_t value){
#ifdef CONFIG_FULL_SELFTEST
	if(p->hba&&p->hba->test_write){
		p->hba->test_write(p->hba,p,reg,value);
		return;
	}
#endif
	mmio_write32(p->regs+reg,value);
}
static void hba_write(ahci_hba*h,unsigned reg,uint32_t value){
#ifdef CONFIG_FULL_SELFTEST
	if(h->test_write){
		h->test_write(h,NULL,reg,value);
		return;
	}
#endif
	mmio_write32(h->mmio+reg,value);
}

bool ahci_hba_irq(unsigned irq,void*arg){
	ahci_hba*h=arg;
	bool handled=false;
	(void)irq;
	if(!h)return false;
	if(h->mmio){
		uint32_t irq_stat=mmio_read32(h->mmio+AHCI_IS);
		uint32_t pending=irq_stat&h->ports_implemented;
		for(unsigned i=0;i<AHCI_MAX_PORTS&&pending;i++){
			ahci_port*p=&h->ports[i];
			uint32_t status;
			if(!(pending&BIT(i))||!p->regs)continue;
			status=port_read(p,AHCI_P_IS);
			if(!status)continue;
			__atomic_fetch_or(&p->irq_status,status,__ATOMIC_ACQ_REL);
			port_write(p,AHCI_P_IS,status);
			port_write(p,AHCI_P_SERR,port_read(p,AHCI_P_SERR));
			if(p->event_initialized)complete(&p->command_event);
			handled=true;
		}
		if(irq_stat)hba_write(h,AHCI_IS,irq_stat);
	}else{
		for(unsigned i=0;i<AHCI_MAX_PORTS;i++){
			ahci_port*p=&h->ports[i];
			uint32_t status;
			if(!p->regs||!p->event_initialized)continue;
			status=port_read(p,AHCI_P_IS);
			if(!status)continue;
			__atomic_fetch_or(&p->irq_status,status,__ATOMIC_ACQ_REL);
			port_write(p,AHCI_P_IS,status);
			port_write(p,AHCI_P_SERR,port_read(p,AHCI_P_SERR));
			complete(&p->command_event);
			handled=true;
		}
	}
	return handled;
}

struct device*ahci_port_dma_device(const ahci_port*p){
	return p&&p->hba?p->hba->dma_dev:NULL;
}

static void port_delay_ms(unsigned delay){
	if(timer_is_initialized()){
		uint64_t deadline=timer_read_milliseconds()+delay;
		while(timer_read_milliseconds()<deadline)cpu_relax();
	}else{
		uint64_t spins=(uint64_t)delay*100000;
		while(spins--)cpu_relax();
	}
}

static int wait_clear(ahci_port*p,unsigned reg,uint32_t mask,unsigned timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	unsigned spins=10000000;
	while(port_read(p,reg)&mask){
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
	return 0;
}

static int port_stop(ahci_port*p){
	uint32_t cmd=port_read(p,AHCI_P_CMD);
	port_write(p,AHCI_P_CMD,cmd&~AHCI_P_CMD_ST);
	CHKRET(wait_clear(p,AHCI_P_CMD,AHCI_P_CMD_CR,500));
	cmd=port_read(p,AHCI_P_CMD);
	port_write(p,AHCI_P_CMD,cmd&~AHCI_P_CMD_FRE);
	return wait_clear(p,AHCI_P_CMD,AHCI_P_CMD_FR,500);
}

static int port_start(ahci_port*p){
	uint32_t cmd;
	CHKRET(wait_clear(p,AHCI_P_CMD,AHCI_P_CMD_CR|AHCI_P_CMD_FR,500));
	cmd=port_read(p,AHCI_P_CMD)|AHCI_P_CMD_FRE;
	port_write(p,AHCI_P_CMD,cmd);
	port_write(p,AHCI_P_CMD,cmd|AHCI_P_CMD_ST);
	return 0;
}

/*
 * As sata_link_resume and sata_link_debounce: past the 200 ms a PHY may
 * take to see a device at all, a port whose detection stays at "no device"
 * for 100 ms has nothing on it, rather than every empty port costing a
 * second.
 */
static int wait_link(ahci_port*p){
	uint64_t now=timer_read_milliseconds(),start=now,deadline=now+1000,changed=now;
	unsigned spins=10000000;
	uint32_t last_det=UINT32_MAX;
	for(;;){
		uint32_t ssts=port_read(p,AHCI_P_SSTS),det=ssts&0x0f;
		if(det==3&&((ssts>>8)&0x0f)==1)return 0;
		if(ssts==UINT32_MAX)RET(ENODEV);
		if(timer_is_initialized()){
			now=timer_read_milliseconds();
			if(det!=last_det)last_det=det,changed=now;
			else if(det==0&&now-changed>=100&&now-start>=200)return ENODEV;
			if(now>=deadline)RET(ENODEV);
		}else if(!--spins)RET(ENODEV);
		cpu_relax();
	}
}

static void port_power_on(ahci_port*p){
	uint32_t cmd=port_read(p,AHCI_P_CMD)|AHCI_P_CMD_POD;
	if(p->hba->capabilities&AHCI_CAP_SSS)cmd|=AHCI_P_CMD_SUD;
	cmd=(cmd&~AHCI_P_CMD_ICC_MASK)|AHCI_P_CMD_ICC_ACTIVE;
	port_write(p,AHCI_P_CMD,cmd);
}

static int wait_signature(ahci_port*p){
	uint64_t deadline=timer_read_milliseconds()+500;
	unsigned spins=5000000;
	for(;;){
		uint32_t signature=port_read(p,AHCI_P_SIG);
		if(signature==AHCI_SIG_ATA)return 0;
		if(signature!=0&&signature!=UINT32_MAX)RET(ENODEV);
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ENODEV);
		}else if(!--spins)RET(ENODEV);
		cpu_relax();
	}
}

void ahci_build_fis(
	uint8_t*fis,uint8_t command,uint64_t lba,uint16_t count,bool lba48
){
	memzero(fis,64);
	fis[0]=0x27,fis[1]=0x80,fis[2]=command;
	fis[4]=(uint8_t)lba,fis[5]=(uint8_t)(lba>>8),fis[6]=(uint8_t)(lba>>16);
	fis[7]=0x40;
	if(lba48){
		fis[8]=(uint8_t)(lba>>24),fis[9]=(uint8_t)(lba>>32);
		fis[10]=(uint8_t)(lba>>40),fis[12]=(uint8_t)count,fis[13]=(uint8_t)(count>>8);
	}else{
		fis[7]|=(uint8_t)((lba>>24)&0x0f),fis[12]=(uint8_t)count;
	}
}

static int port_comreset(ahci_port*p){
	uint32_t sctl=port_read(p,AHCI_P_SCTL);
	port_write(p,AHCI_P_SCTL,(sctl&~AHCI_P_SCTL_DET_MASK)|AHCI_P_SCTL_DET_INIT);
	port_delay_ms(1);
	port_write(p,AHCI_P_SCTL,sctl&~AHCI_P_SCTL_DET_MASK);
	CHKRET(wait_link(p));
	if(unlikely(port_read(p,AHCI_P_CI)|port_read(p,AHCI_P_SACT)))RET(EBUSY);
	port_write(p,AHCI_P_SERR,0xffffffff);
	port_write(p,AHCI_P_IS,0xffffffff);
	return 0;
}

static int port_recover(ahci_port*p){
	int r;
	bool was_online=p->online;
	p->online=false;
	if(unlikely((r=port_stop(p))!=0))return r;
	if(unlikely((r=port_comreset(p))!=0))return r;
	if(unlikely((r=port_start(p))!=0))return r;
	if(unlikely((r=wait_signature(p))!=0)){
		(void)port_stop(p);
		return r;
	}
	p->online=was_online;
	return 0;
}

int ahci_issue(
	ahci_port*p,uint8_t command,uint64_t lba,
	uint16_t count,bool write,void*data,size_t length
){
	ahci_command_header*h;
	ahci_command_table*t;
	dma_direction direction=write?DMA_TO_DEVICE:DMA_FROM_DEVICE;
	dma_addr_t table_address;
	uint64_t deadline;
	uint32_t status;
	unsigned timeout_ms=5000;
	int r=0,wait;
	if(unlikely(!p||!p->dma||!p->bounce||(length!=0)!=!!data||length>AHCI_BOUNCE_SIZE||length>0x400000))RET(EINVAL);
	if(unlikely(!p->hba->supports_64bit&&(p->bounce_address>UINT32_MAX||
		(length&&length-1>UINT32_MAX-p->bounce_address))))RET(EOVERFLOW);
	if(unlikely((r=wait_clear(p,AHCI_P_TFD,AHCI_TFD_BSY|AHCI_TFD_DRQ,1000))!=0)){
		(void)port_recover(p);
		return r;
	}
	if(unlikely((port_read(p,AHCI_P_CI)|port_read(p,AHCI_P_SACT))&BIT(0))){
		(void)port_recover(p);
		RET(EBUSY);
	}
	h=&p->dma->headers[0],t=&p->dma->table;
	memzero(h,sizeof(*h)),memzero(t,sizeof(*t));
	table_address=p->dma_address+offsetof(ahci_port_dma,table);
	h->flags=ahci_le16(5|(write?BIT(6):0));
	h->prdt_length=ahci_le16(length?1:0);
	h->table_low=ahci_le32((uint32_t)table_address);
	h->table_high=ahci_le32((uint32_t)(table_address>>32));
	ahci_build_fis(t->fis,command,lba,count,p->lba48);
	if(length){
		if(write)memcpy(p->bounce,data,length);
		t->prdt.data_low=ahci_le32((uint32_t)p->bounce_address);
		t->prdt.data_high=ahci_le32((uint32_t)(p->bounce_address>>32));
		t->prdt.bytes=ahci_le32((uint32_t)length-1);
		dma_sync_single_for_device(ahci_port_dma_device(p),p->bounce_address,length,direction);
	}
	dma_sync_single_for_device(ahci_port_dma_device(p),p->dma_address,sizeof(*p->dma),DMA_BIDIRECTIONAL);
	port_write(p,AHCI_P_IS,0xffffffff);
	port_write(p,AHCI_P_SERR,0xffffffff);
	if(p->hba->mmio)hba_write(p->hba,AHCI_IS,BIT(p->number));
	port_write(p,AHCI_P_IE,AHCI_P_IS_IRQ_MASK);
	__atomic_store_n(&p->irq_status,0,__ATOMIC_RELEASE);
	mem_barrier();
	port_write(p,AHCI_P_CI,BIT(0));
	#ifdef CONFIG_FULL_SELFTEST
	if(p->test_timeout_ms)timeout_ms=p->test_timeout_ms;
	#endif
	deadline=timer_read_milliseconds()+timeout_ms;
	for(;;){
		uint32_t ci=port_read(p,AHCI_P_CI);
		uint32_t irq=port_read(p,AHCI_P_IS)|
			__atomic_load_n(&p->irq_status,__ATOMIC_ACQUIRE);
		if(irq&AHCI_P_IS_ERROR_MASK){
			r=EIO;
			break;
		}
		if(!(ci&BIT(0)))break;
		#ifdef CONFIG_FULL_SELFTEST
		if(p->test_before_wait)p->test_before_wait(p);
		#endif
		if(timer_is_initialized()){
			uint64_t now=timer_read_milliseconds(),left;
			if(now>=deadline){r=ETIMEDOUT;break;}
			left=p->hba->polling?1:deadline-now;
			wait=wait_for_completion_uninterruptible_timeout(
				&p->command_event,left);
			if(wait==ENOTSUP)
				wait=wait_for_completion_cycle_timeout(
					&p->command_event,left);
			/* The deadline above bounds the poll, not this wait. */
			if(p->hba->polling)continue;
		}else{
			wait=wait_for_completion_cycle_timeout(
				&p->command_event,timeout_ms);
		}
		if(wait==ENOTSUP)wait=ETIMEDOUT;
		if(wait){
			uint32_t after_irq=port_read(p,AHCI_P_IS)|
				__atomic_load_n(&p->irq_status,__ATOMIC_ACQUIRE);
			if(after_irq&AHCI_P_IS_ERROR_MASK){
				r=EIO;
				break;
			}
			if(!(port_read(p,AHCI_P_CI)&BIT(0))){
				r=0;
				break;
			}
			r=wait;
			break;
		}
	}
	status=port_read(p,AHCI_P_IS)|
		__atomic_load_n(&p->irq_status,__ATOMIC_ACQUIRE);
	dma_sync_single_for_cpu(ahci_port_dma_device(p),p->dma_address,sizeof(*p->dma),DMA_BIDIRECTIONAL);
	if(!r&&(status&AHCI_P_IS_ERROR_MASK||
		port_read(p,AHCI_P_TFD)&(AHCI_TFD_ERR|AHCI_TFD_DRQ|
			AHCI_TFD_DF|AHCI_TFD_BSY)))r=EIO;
	if(!r&&length&&ahci_le32(h->transferred)!=length)r=EIO;
	if(status)port_write(p,AHCI_P_IS,status);
	port_write(p,AHCI_P_SERR,port_read(p,AHCI_P_SERR));
	if(unlikely(r!=0)){
		(void)port_recover(p);
		return r;
	}
	if(length&&!write){
		dma_sync_single_for_cpu(ahci_port_dma_device(p),p->bounce_address,length,DMA_FROM_DEVICE);
		memcpy(data,p->bounce,length);
	}
	return 0;
}

static void ata_string(char*out,size_t size,const uint16_t*words,size_t count){
	size_t n=MIN(size-1,count*2),end;
	for(size_t i=0;i<n;i++){
		uint16_t word=ahci_le16(words[i/2]);
		out[i]=(char)(i&1?word:word>>8);
	}
	end=n;
	while(end&&out[end-1]==' ')end--;
	out[end]=0;
}

int ahci_parse_identify(ahci_port*p,const uint16_t*id){
	uint16_t word83,word106;
	uint64_t sectors;
	uint32_t sector_size=512;
	bool valid83;
	if(unlikely(!p||!id))RET(EINVAL);
	word83=ahci_le16(id[83]),word106=ahci_le16(id[106]);
	valid83=(word83&0xc000)==0x4000;
	p->lba48=valid83&&!!(word83&BIT(10));
	p->flush=valid83&&!!(word83&BIT(12));
	p->flush_ext=valid83&&!!(word83&BIT(13));
	if(p->lba48)sectors=(uint64_t)ahci_le16(id[100])|
		((uint64_t)ahci_le16(id[101])<<16)|((uint64_t)ahci_le16(id[102])<<32)|
		((uint64_t)ahci_le16(id[103])<<48);
	else sectors=(uint32_t)ahci_le16(id[60])|((uint32_t)ahci_le16(id[61])<<16);
	if(unlikely(p->lba48&&sectors>ATA_LBA48_MAX+1))RET(EOVERFLOW);
	if((word106&0xc000)==0x4000&&(word106&BIT(12))){
		uint32_t words=(uint32_t)ahci_le16(id[117])|((uint32_t)ahci_le16(id[118])<<16);
		if(unlikely(words>UINT32_MAX/2))RET(EOVERFLOW);
		sector_size=words*2;
	}
	if(unlikely(!sectors||sector_size<512||sector_size%512))RET(EINVAL);
	p->sectors=sectors,p->sector_size=sector_size;
	ata_string(p->serial,sizeof(p->serial),id+10,10);
	ata_string(p->revision,sizeof(p->revision),id+23,4);
	ata_string(p->model,sizeof(p->model),id+27,20);
	return 0;
}

int ahci_port_init(ahci_port*p){
	uint16_t identify[256];
	dma_addr_t fis_address;
	int r;
	if(unlikely(!p||!p->hba||!p->hba->dma_dev||!p->regs))RET(EINVAL);
	completion_init(&p->command_event,"ahci-command");
	p->event_initialized=true;
	__atomic_store_n(&p->irq_status,0,__ATOMIC_RELEASE);
	port_power_on(p);
	CHKRET(wait_link(p));
	if(unlikely(!(p->dma=dma_alloc_coherent(ahci_port_dma_device(p),sizeof(*p->dma),&p->dma_address))))RET(ENOMEM);
	p->bounce=dma_alloc_coherent(ahci_port_dma_device(p),AHCI_BOUNCE_SIZE,&p->bounce_address);
	if(unlikely(!p->bounce)){
		r=ENOMEM;
		goto fail;
	}
	if(unlikely(!p->hba->supports_64bit&&(p->dma_address>UINT32_MAX||
		sizeof(*p->dma)-1>UINT32_MAX-p->dma_address||
		p->bounce_address>UINT32_MAX||
		AHCI_BOUNCE_SIZE-1>UINT32_MAX-p->bounce_address))){
		r=EOVERFLOW;
		goto fail;
	}
	if(unlikely((r=port_stop(p))!=0))goto fail;
	fis_address=p->dma_address+offsetof(ahci_port_dma,received_fis);
	port_write(p,AHCI_P_CLB,(uint32_t)p->dma_address);
	port_write(p,AHCI_P_CLBU,(uint32_t)(p->dma_address>>32));
	port_write(p,AHCI_P_FB,(uint32_t)fis_address);
	port_write(p,AHCI_P_FBU,(uint32_t)(fis_address>>32));
	port_write(p,AHCI_P_IE,0);
	port_write(p,AHCI_P_SERR,0xffffffff);
	port_write(p,AHCI_P_IS,0xffffffff);
	if(p->hba->mmio)hba_write(p->hba,AHCI_IS,BIT(p->number));
	if(unlikely((r=port_start(p))!=0))goto fail_stop;
	port_write(p,AHCI_P_IE,AHCI_P_IS_IRQ_MASK);
	if(unlikely((r=wait_signature(p))!=0))goto fail_stop;
	memzero(identify,sizeof(identify));
	if(unlikely((r=ahci_issue(p,ATA_CMD_IDENTIFY,0,0,false,identify,sizeof(identify)))!=0))goto fail_stop;
	if(unlikely((r=ahci_parse_identify(p,identify))!=0))goto fail_stop;
	p->online=true;
	return 0;
fail_stop:
	p->online=false;
	if(unlikely(port_stop(p)!=0)){
		return r;
	}
fail:
	if(p->bounce)dma_free_coherent(ahci_port_dma_device(p),AHCI_BOUNCE_SIZE,p->bounce,p->bounce_address);
	if(p->dma)dma_free_coherent(ahci_port_dma_device(p),sizeof(*p->dma),p->dma,p->dma_address);
	p->bounce=NULL,p->dma=NULL;
	return r;
}

int ahci_port_quiesce(ahci_port*p){
	if(unlikely(!p))return EINVAL;
	p->online=false;
	if(p->dma){
		int r=port_stop(p);
		if(r)return r;
	}
	if(p->regs)port_write(p,AHCI_P_IE,0);
	return 0;
}

int ahci_port_destroy(ahci_port*p){
	int r;
	if(unlikely(!p))return EINVAL;
	if((r=ahci_port_quiesce(p))!=0)return r;
	if(p->bounce)dma_free_coherent(ahci_port_dma_device(p),AHCI_BOUNCE_SIZE,p->bounce,p->bounce_address);
	if(p->dma)dma_free_coherent(ahci_port_dma_device(p),sizeof(*p->dma),p->dma,p->dma_address);
	p->bounce=NULL,p->dma=NULL;
	p->event_initialized=false;
	#ifdef CONFIG_FULL_SELFTEST
	p->test_before_wait=NULL;
	#endif
	return 0;
}
