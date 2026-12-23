/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * AHCI command-format self test
 */

#define TAG "ahci-test"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include"../../drivers/storage/ata/ahci-internal.h"

static void set_ata_string(uint16_t*words,size_t count,const char*value){
	for(size_t i=0;i<count;i++){
		uint8_t a=' ',b=' ';
		if(i*2<strlen(value))a=(uint8_t)value[i*2];
		if(i*2+1<strlen(value))b=(uint8_t)value[i*2+1];
		words[i]=((uint16_t)a<<8)|b;
	}
}

typedef struct ahci_dma_worker{
	ahci_port*port;
	irq_domain*domain;
	unsigned loops;
	unsigned dispatches;
	bool armed;
	bool stop;
	bool dispatching;
	bool override_ie;
	bool ack_port_is;
	bool ack_hba_is;
	bool ack_order_bad;
	bool ack_failed;
	uint32_t override_mask;
}ahci_dma_worker;

static ahci_dma_worker*ahci_test_worker;

static void ahci_test_mmio_write(
	ahci_hba*hba,ahci_port*port,unsigned reg,uint32_t value
){
	ahci_dma_worker*worker=ahci_test_worker;
	uint8_t*base;
	uint32_t current;
	if(port)base=port->regs;
	else if(hba)base=hba->mmio;
	else return;
	if(!base)return;
	if(!port&&reg==AHCI_IS){
		current=mmio_read32(base+reg);
		mmio_write32(base+reg,current&~value);
		if(worker&&worker->dispatching&&value){
			if(!worker->ack_port_is)worker->ack_order_bad=true;
			worker->ack_hba_is=true;
		}
		return;
	}
	if(port&&(reg==AHCI_P_IS||reg==AHCI_P_SERR)){
		current=mmio_read32(base+reg);
		mmio_write32(base+reg,current&~value);
		if(reg==AHCI_P_IS&&worker&&worker->dispatching&&
			worker->port==port&&value)
			worker->ack_port_is=true;
		return;
	}
	mmio_write32(base+reg,value);
}

static void ahci_test_arm_worker(ahci_port*port){
	ahci_dma_worker*worker=ahci_test_worker;
	if(!worker)return;
	if(worker->override_ie&&port)
		mmio_write32(port->regs+AHCI_P_IE,worker->override_mask);
	__atomic_store_n(&worker->armed,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<1000&&__atomic_load_n(&worker->armed,__ATOMIC_ACQUIRE);i++)
		task_yield();
}

static int ahci_dma_worker_main(void*argument){
	ahci_dma_worker*worker=argument;
	ahci_port*port=worker->port;
	while(!__atomic_load_n(&worker->stop,__ATOMIC_ACQUIRE)){
		worker->loops++;
		if(port->dma&&port->regs&&(mmio_read32(port->regs+AHCI_P_CI)&BIT(0))&&
			__atomic_exchange_n(&worker->armed,false,__ATOMIC_ACQ_REL)){
			uint8_t opcode=port->dma->table.fis[2];
			size_t length=(size_t)port->dma->table.prdt.bytes+1U;
			uint32_t port_is,port_ie;
			if(opcode==ATA_CMD_IDENTIFY){
				uint16_t*identify=(uint16_t*)port->bounce;
				memzero(port->bounce,AHCI_BOUNCE_SIZE);
				identify[83]=BIT(14)|BIT(13)|BIT(12)|BIT(10);
				identify[100]=0x1000,identify[106]=BIT(14)|BIT(12);
				identify[117]=256;
			}else if(length)memset(port->bounce,0xa5,length);
			port->dma->headers[0].transferred=(uint32_t)length;
			port_is=mmio_read32(port->regs+AHCI_P_IS)|AHCI_P_IS_DHRS;
			mmio_write32(port->regs+AHCI_P_IS,port_is);
			mmio_write32(port->regs+AHCI_P_SERR,0);
			mmio_write32(port->regs+AHCI_P_CI,0);
			port_ie=mmio_read32(port->regs+AHCI_P_IE);
			if(port->hba->mmio&&(port_is&port_ie)&&worker->domain){
				uint32_t hba_is=mmio_read32(port->hba->mmio+AHCI_IS);
				mmio_write32(port->hba->mmio+AHCI_IS,hba_is|BIT(0));
				worker->dispatching=true;
				worker->ack_port_is=false;
				worker->ack_hba_is=false;
				worker->ack_order_bad=false;
				(void)irq_dispatch_domain(worker->domain,0,0);
				worker->dispatching=false;
				worker->dispatches++;
				if(!worker->ack_port_is||!worker->ack_hba_is||
					worker->ack_order_bad||
					mmio_read32(port->regs+AHCI_P_IS)||
					mmio_read32(port->hba->mmio+AHCI_IS))
					worker->ack_failed=true;
			}
		}
		task_yield();
	}
	return 0;
}

static void ahci_test_complete_without_irq(ahci_port*port){
	port->test_before_wait=NULL;
	port->dma->headers[0].transferred=512U;
	mmio_write32(port->regs+AHCI_P_CI,0);
	mmio_write32(port->regs+AHCI_P_IS,AHCI_P_IS_DHRS);
}

static unsigned ahci_test_polls;

static void ahci_test_complete_third_poll(ahci_port*port){
	if(++ahci_test_polls==3)ahci_test_complete_without_irq(port);
}

static int ahci_test_irq_begin(
	ahci_hba*hba,irq_chip*chip,irq_domain**domain_out,unsigned*irq_out
){
	irq_domain*domain;
	unsigned irq=IRQ_SPURIOUS;
	int r;
	if(!hba||!chip||!domain_out||!irq_out)return EINVAL;
	*domain_out=NULL,*irq_out=IRQ_SPURIOUS;
	if(!(domain=irq_domain_create("ahci-selftest",NULL,-1,1,
		chip,NULL,hba,NULL,IRQ_DOMAIN_UNANCHORED)))return ENOMEM;
	if((r=irq_domain_create_mapping(domain,0,IRQ_TYPE_LEVEL_HIGH,&irq))!=0){
		(void)irq_domain_remove(domain);
		return r;
	}
	if((r=irq_register(irq,ahci_hba_irq,hba,"ahci-selftest"))!=0){
		(void)irq_domain_dispose_mapping(irq);
		(void)irq_domain_remove(domain);
		return r;
	}
	irq_enable(irq);
	*domain_out=domain,*irq_out=irq;
	return 0;
}

static void ahci_test_irq_end(
	irq_domain*domain,unsigned irq,ahci_hba*hba
){
	if(irq!=IRQ_SPURIOUS){
		irq_disable(irq);
		(void)irq_unregister_handler(irq,ahci_hba_irq,hba);
		(void)irq_domain_dispose_mapping(irq);
	}
	if(domain)(void)irq_domain_remove(domain);
}

static int ahci_dma_fixture_begin(
	ahci_port*port,uint8_t*regs,ahci_dma_worker*worker_state,
	task**worker_out,bool*worker_started
){
	int r;
	*worker_out=NULL;
	*worker_started=false;
	if(!port||!regs)return ENOMEM;
	port->regs=regs;
	worker_state->port=port;
	*worker_out=task_create_kernel_ex("ahci-dma-test",ahci_dma_worker_main,
		worker_state,TASK_PRIORITY_DEFAULT,false);
	if(!*worker_out)return ENOMEM;
	if(task_start(*worker_out)){
		task_free(*worker_out);
		*worker_out=NULL;
		return ENOMEM;
	}
	*worker_started=true;
	if((r=ahci_port_init(port))!=0)return r;
	return 0;
}

int ahci_selftest(void){
	uint8_t fis[64];
	uint8_t inquiry[5];
	uint8_t sector[512]={0};
	uint16_t identify[256];
	ahci_port port={0};
	ahci_hba*hba=NULL;
	scsi_host*host=NULL;
	scsi_device*device=NULL;
	scsi_command command={0};
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	log_debug("=== AHCI self test start ===");
	if(!(device=zalloc(sizeof(*device)))||
		!(host=zalloc(sizeof(*host)))){
		log_error("FAIL: allocate a synthetic SCSI disk and host");
		free(device),free(host);
		return ENOMEM;
	}
	device->host=host,command.device=device;
	ahci_build_fis(fis,ATA_CMD_WRITE_DMA_EXT,0x112233445566ULL,0x1234,true);
	check(
		fis[0]==0x27&&fis[1]==0x80&&fis[2]==ATA_CMD_WRITE_DMA_EXT&&fis[4]==0x66&&fis[5]==0x55&&fis[6]==0x44&&fis[8]==0x33&&
		fis[9]==0x22&&fis[10]==0x11&&fis[12]==0x34&&fis[13]==0x12,
		"build a 48-bit register FIS"
	);
	memzero(identify,sizeof(identify));
	identify[83]=BIT(14)|BIT(13)|BIT(12)|BIT(10);
	identify[100]=0x5678,identify[101]=0x1234;
	identify[106]=BIT(14)|BIT(12),identify[117]=2048;
	set_ata_string(identify+27,20,"BIGFOOT SATA DISK");
	set_ata_string(identify+23,4,"1.0");
	check(
		ahci_parse_identify(&port,identify)==0&&port.lba48&&port.flush&&port.flush_ext&&
		ahci_flush_command(&port)==ATA_CMD_FLUSH_EXT&&port.sectors==0x12345678&&port.sector_size==4096,
		"parse LBA48 capacity, sector size and extended flush"
	);
	check(!strcmp(port.model,"BIGFOOT SATA DISK")&&!strcmp(port.revision,"1.0"),"decode ATA identification strings");
	memzero(identify,sizeof(identify));
	identify[60]=0x1000,identify[83]=BIT(14)|BIT(12);
	check(
		ahci_parse_identify(&port,identify)==0&&!port.lba48&&port.flush&&!port.flush_ext&&ahci_flush_command(&port)==ATA_CMD_FLUSH,
		"select legacy flush from valid IDENTIFY capability bits"
	);
	hba=zalloc(sizeof(*hba));
	check(hba!=NULL,"allocate a synthetic HBA");
	if(hba){
		pci_dev pci={0};
		struct device dma_device={0};
		uint8_t *regs=NULL,*hba_regs=NULL;
		ahci_dma_worker worker_state={0};
		task*worker=NULL;
		bool worker_started=false;
		irq_chip irq_chip_fixture={.name="ahci-selftest"};
		irq_domain*irq_domain_fixture=NULL;
		unsigned irq_fixture=IRQ_SPURIOUS;
		int init_result,irq_result;
		dma_device.dma_mask=UINT64_MAX,dma_device.coherent_dma_mask=UINT64_MAX;
		hba->pdev=&pci;
		hba->supports_64bit=true;
		hba->ports[0]=port,hba->ports[0].hba=hba;
		pci.dev=NULL;
		{
			ahci_dma_worker skipped_state={0};
			task*skipped_worker=NULL;
			bool skipped_started=false;
			int skipped_result=ahci_dma_fixture_begin(&hba->ports[0],NULL,
				&skipped_state,&skipped_worker,&skipped_started);
			__atomic_store_n(&skipped_state.stop,true,__ATOMIC_RELEASE);
			if(skipped_started)task_join(skipped_worker,NULL);
			else if(skipped_worker)task_free(skipped_worker);
			check(skipped_result==ENOMEM&&!skipped_started&&!skipped_worker,
				"skip the AHCI DMA fixture when register allocation fails before starting a worker");
		}
		regs=zalloc(AHCI_PORT_SIZE);
		hba_regs=zalloc(AHCI_PORT_SIZE);
		check(regs!=NULL&&hba_regs!=NULL,
			"allocate the AHCI port and HBA register fixtures");
		if(regs&&hba_regs){
			pci.dev=&dma_device;
			hba->dma_dev=pci_dma_device(&pci);
			hba->mmio=hba_regs;
			hba->test_write=ahci_test_mmio_write;
			hba->ports_implemented=BIT(0);
			hba->ports[0].number=0;
			hba->ports[0].regs=regs;
			check(ahci_port_dma_device(&hba->ports[0])==&dma_device,
				"use the PCI endpoint device for AHCI DMA");
			pci.dev=NULL;
			hba->dma_dev=NULL;
			check(ahci_port_init(&hba->ports[0])==EINVAL,
				"reject AHCI DMA when no endpoint device is available");
			pci.dev=&dma_device;
			hba->dma_dev=pci_dma_device(&pci);
			mmio_write32(regs+AHCI_P_SSTS,(1U<<8)|3U);
			mmio_write32(regs+AHCI_P_SIG,AHCI_SIG_ATA);
			irq_result=ahci_test_irq_begin(hba,&irq_chip_fixture,
				&irq_domain_fixture,&irq_fixture);
			check(!irq_result,
				"register the AHCI interrupt through an IRQ domain");
			if(!irq_result){
				worker_state.domain=irq_domain_fixture;
				hba->ports[0].test_before_wait=ahci_test_arm_worker;
				hba->ports[0].test_timeout_ms=100;
				ahci_test_worker=&worker_state;
				init_result=ahci_dma_fixture_begin(&hba->ports[0],regs,
					&worker_state,&worker,&worker_started);
				if(init_result){
					log_error("ahci-test: DMA fixture init failed: %s",
						strerror(init_result));
					log_debug("ahci-test: DMA fixture worker loops %u cmd %08x ci %08x sig %08x ssts %08x transferred %u",
						worker_state.loops,mmio_read32(regs+AHCI_P_CMD),
						mmio_read32(regs+AHCI_P_CI),mmio_read32(regs+AHCI_P_SIG),
						mmio_read32(regs+AHCI_P_SSTS),
						hba->ports[0].dma?(unsigned)hba->ports[0].dma->headers[0].transferred:0U);
				}
				check(!init_result,"allocate AHCI DMA through the PCI endpoint");
				if(!init_result){
					check(dma_device_has_mappings(&dma_device)&&
						dma_is_coherent_allocation(&dma_device,hba->ports[0].dma_address,
							sizeof(*hba->ports[0].dma)),
						"charge AHCI coherent allocations to the endpoint device");
					memzero(sector,sizeof(sector));
					check(!ahci_issue(&hba->ports[0],ATA_CMD_READ_DMA_EXT,0,1,false,
						sector,sizeof(sector))&&sector[0]==0xa5&&sector[511]==0xa5,
						"sync and issue an AHCI DMA command through the endpoint");
					check(!worker_state.ack_failed&&
						worker_state.dispatches==2&&
						mmio_read32(regs+AHCI_P_IS)==0&&
						mmio_read32(hba_regs+AHCI_IS)==0,
						"clear PxIS before acknowledging HBA IS and leave no pending level");
					worker_state.override_mask=AHCI_P_IS_ERROR_MASK;
					worker_state.override_ie=true;
					check(!ahci_issue(&hba->ports[0],ATA_CMD_READ_DMA_EXT,0,1,false,
						sector,sizeof(sector))&&
						worker_state.dispatches==2,
						"complete a command when PxCI clears without an interrupt event");
					worker_state.override_ie=false;
					mmio_write32(regs+AHCI_P_IE,
						AHCI_P_IS_IRQ_MASK);
					{
						ahci_port timeout_port={0};
						uint8_t *timeout_regs=zalloc(AHCI_PORT_SIZE);
						dma_addr_t timeout_dma=0,timeout_bounce=0;
						uint64_t started;
						if(!timeout_regs){
							check(false,"allocate the AHCI completion timeout fixture");
						}else{
							timeout_port.hba=hba;
							timeout_port.regs=timeout_regs;
							timeout_port.dma=dma_alloc_coherent(&dma_device,
								sizeof(*timeout_port.dma),&timeout_dma);
							timeout_port.bounce=dma_alloc_coherent(&dma_device,
								AHCI_BOUNCE_SIZE,&timeout_bounce);
							timeout_port.dma_address=timeout_dma;
							timeout_port.bounce_address=timeout_bounce;
							mmio_write32(timeout_regs+AHCI_P_SSTS,(1U<<8)|3U);
							mmio_write32(timeout_regs+AHCI_P_SIG,AHCI_SIG_ATA);
							completion_init(&timeout_port.command_event,
								"ahci-timeout-test");
							timeout_port.event_initialized=true;
							timeout_port.test_timeout_ms=20;
							timeout_port.test_before_wait=
								ahci_test_complete_without_irq;
							check(timeout_port.dma&&timeout_port.bounce&&
								!ahci_issue(&timeout_port,ATA_CMD_READ_DMA_EXT,
									0,1,false,sector,sizeof(sector)),
								"complete an AHCI command when PxCI clears without an interrupt event");
							timeout_port.test_before_wait=NULL;
							check(ahci_issue(&timeout_port,ATA_CMD_READ_DMA_EXT,
									0,1,false,sector,sizeof(sector))==ETIMEDOUT,
									"time out an AHCI command while PxCI remains set");
							hba->polling=true;
							timeout_port.test_timeout_ms=0;
							timeout_port.test_before_wait=
								ahci_test_complete_third_poll;
							ahci_test_polls=0;
							mmio_write32(timeout_regs+AHCI_P_CI,0);
							started=timer_read_milliseconds();
							check(!ahci_issue(&timeout_port,ATA_CMD_READ_DMA_EXT,
									0,1,false,sector,sizeof(sector))&&
								ahci_test_polls==3&&
								timer_read_milliseconds()-started<1000,
								"poll an AHCI command to completion when no interrupt ever arrives");
							timeout_port.test_before_wait=NULL;
							timeout_port.test_timeout_ms=20;
							mmio_write32(timeout_regs+AHCI_P_CI,0);
							complete(&timeout_port.command_event);
							check(ahci_issue(&timeout_port,ATA_CMD_READ_DMA_EXT,
									0,1,false,sector,sizeof(sector))==ETIMEDOUT,
								"time out a polled AHCI command despite a stray completion event");
							hba->polling=false;
						}
						if(timeout_port.bounce)dma_free_coherent(&dma_device,
							AHCI_BOUNCE_SIZE,timeout_port.bounce,timeout_bounce);
						if(timeout_port.dma)dma_free_coherent(&dma_device,
							sizeof(*timeout_port.dma),timeout_port.dma,timeout_dma);
						free(timeout_regs);
					}
					mmio_write32(regs+AHCI_P_CMD,AHCI_P_CMD_CR);
					(void)ahci_port_destroy(&hba->ports[0]);
					check(dma_device_has_mappings(&dma_device),
						"retain AHCI DMA when probe teardown cannot stop the port");
					mmio_write32(regs+AHCI_P_CMD,0);
					ahci_port_destroy(&hba->ports[0]);
					check(!dma_device_has_mappings(&dma_device),
						"retry AHCI probe teardown before releasing endpoint DMA");
				}
				ahci_test_worker=NULL;
				__atomic_store_n(&worker_state.stop,true,__ATOMIC_RELEASE);
				if(worker_started)task_join(worker,NULL);
				else if(worker)task_free(worker);
				ahci_test_irq_end(irq_domain_fixture,irq_fixture,hba);
			}
			hba->ports[0].online=true;
			host->hostdata=hba;
			command.cdb[0]=SCSI_OP_INQUIRY,command.cdb_len=6;
			command.direction=SCSI_DATA_FROM_DEVICE;
			command.data=inquiry,command.data_len=sizeof(inquiry),command.resid=sizeof(inquiry);
			check(ahci_scsi_queue(&command)==0&&command.resid==0&&
				inquiry[0]==SCSI_TYPE_DISK&&inquiry[4]==31,
				"serve the minimum five-byte SCSI INQUIRY");
			memzero(&command,sizeof(command)),command.device=device;
			command.cdb[0]=SCSI_OP_READ_10,command.cdb_len=10;
			command.direction=SCSI_DATA_FROM_DEVICE;
			check(ahci_scsi_queue(&command)==0&&command.resid==0,"complete a zero-block SCSI read without issuing ATA I/O");
			memzero(&command,sizeof(command)),command.device=device;
			command.cdb[0]=SCSI_OP_WRITE_10,command.cdb[1]=SCSI_RW_FUA;
			command.cdb_len=10,command.cdb[8]=1;
			command.direction=SCSI_DATA_TO_DEVICE;
			command.data=sector,command.data_len=sizeof(sector);
			hba->ports[0].flush=false,hba->ports[0].flush_ext=false;
			check(ahci_scsi_queue(&command)==ENOTSUP,"reject FUA writes when the device cannot flush its cache");
		}
		free(regs);
		free(hba_regs);
		free(hba);
	}
	free(device),free(host);
	memzero(identify,sizeof(identify));
	check(ahci_parse_identify(&port,identify)==EINVAL,"reject an empty IDENTIFY response");
	log_info("=== AHCI self test done: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ahci,"ahci","AHCI self test",ahci_selftest,SELFTEST_DEFAULT);
