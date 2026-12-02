/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Polling xHCI host-controller core based on the xHCI 1.x programming model
 */

#define TAG "xhci"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include <kernel/core/boot-trace.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/soc/dma.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../xhci.h"
#if defined(CONFIG_FULL_SELFTEST)
#include<kernel/tests/selftest.h>
#endif

#define XHCI_LEGACY_BIOS_OWNED  BIT(16)
#define XHCI_LEGACY_OS_OWNED    BIT(24)
#define XHCI_LEGACY_DISABLE_SMI ((7U<<1)|(0xffU<<5)|(7U<<17))
#define XHCI_LEGACY_SMI_EVENTS  (7U<<29)
#define PCI_VENDOR_ID_ASMEDIA   0x1b21
#define PCI_VENDOR_ID_AMD       0x1022
#define PCI_VENDOR_ID_ATI       0x1002
#define PCI_VENDOR_ID_RENESAS   0x1912
#define PCI_VENDOR_ID_TI        0x104c
#define PCI_VENDOR_ID_VIA       0x1106
#define PCI_VENDOR_ID_ZHAOXIN   0x1d17

static void xhci_trace_failure(xhci_controller *xhci, const char *stage, int error)
{
	uintptr_t trace_base;
	size_t trace_size;
	size_t op_offset, runtime_offset, doorbell_offset;
	unsigned int memory;
	int saved_errno = errno;

	if (!xhci || !xhci->dev)
		return;
	dev_warn(xhci->dev, "xHCI controller failure at %s: %s",
		 stage, strerror(error));
	if (!boot_trace_get_range(&trace_base, &trace_size))
		return;
	op_offset = xhci->op ? (uintptr_t)xhci->op - (uintptr_t)xhci->base : 0;
	runtime_offset = xhci->runtime ? (uintptr_t)xhci->runtime - (uintptr_t)xhci->base : 0;
	doorbell_offset = xhci->doorbells ? (uintptr_t)xhci->doorbells - (uintptr_t)xhci->base : 0;
	memory = (!!xhci->dcbaa) | (!!xhci->command_ring.trbs << 1) |
		 (!!xhci->event_ring.trbs << 2) | (!!xhci->erst << 3) |
		 (!!xhci->scratchpads << 4);
	dev_debug(xhci->dev,
		 "xHCI trace stage=%s error=%d version=%#x hcc=%#x"
		 " op=%#zx rt=%#zx db=%#zx"
			 " run=%u swquiet=%u retained=%u dead=%u started=%u registered=%u"
			 " irq=%u/%u/%u mode=%u mem=%#x"
		 " cmd=%#" FMT_H64 " event=%#" FMT_H64 " dcbaa=%#" FMT_H64
		 " erst=%#" FMT_H64,
		 stage, error, xhci->version, xhci->hcc_params,
		 op_offset, runtime_offset, doorbell_offset, xhci->running,
			xhci->dma_quiesced, xhci->dma_retained, xhci->dead,
			xhci->hcd.started, xhci->hcd.bus.registered,
		 xhci->irq.irq, xhci->irq.registered, xhci->irq.vectors,
		 xhci->pdev ? xhci->pdev->irq_mode : 0, memory,
		 xhci->command_ring.dma, xhci->event_ring.dma, xhci->dcbaa_dma,
		 xhci->erst_dma);
	errno = saved_errno;
}

static void xhci_trace_run_state(xhci_controller *xhci)
{
	struct {
		pci_dev *dev;
		char name[sizeof(((pci_dev *)0)->name)];
		uint16_t command;
		int result;
		int read_errno;
	} pci_state[32];
	uintptr_t trace_base, base, op, runtime;
	size_t trace_size;
	uint32_t command, status, page_sizes, config, iman, erst_size;
	uint64_t crcr, dcbaap, erst_base, erdp;
	uint16_t pci_command = 0;
	pci_dev *at;
	unsigned int levels = 0;
	bool truncated = false, cycle = false;
	int pci_r = ENODEV;
	int saved_errno = errno;

	if (!xhci || !xhci->dev || !xhci->base || !xhci->op || !xhci->runtime ||
	    !boot_trace_get_range(&trace_base, &trace_size))
		return;
	base = (uintptr_t)xhci->base;
	op = (uintptr_t)xhci->op;
	runtime = (uintptr_t)xhci->runtime;
	if (xhci->length < 0x40 || op < base || runtime < base ||
	    op - base > xhci->length - 0x40 ||
	    runtime - base > xhci->length - 0x40)
		return;
	command = mmio_read32(xhci->op);
	status = mmio_read32(xhci->op + 4);
	page_sizes = mmio_read32(xhci->op + 8);
	config = mmio_read32(xhci->op + 0x38);
	crcr = mmio_read32(xhci->op + 0x18);
	crcr |= (uint64_t)mmio_read32(xhci->op + 0x1c) << 32;
	dcbaap = mmio_read32(xhci->op + 0x30);
	dcbaap |= (uint64_t)mmio_read32(xhci->op + 0x34) << 32;
	iman = mmio_read32(xhci->runtime + 0x20);
	erst_size = mmio_read32(xhci->runtime + 0x28);
	erst_base = mmio_read32(xhci->runtime + 0x30);
	erst_base |= (uint64_t)mmio_read32(xhci->runtime + 0x34) << 32;
	erdp = mmio_read32(xhci->runtime + 0x38);
	erdp |= (uint64_t)mmio_read32(xhci->runtime + 0x3c) << 32;
	for (at = xhci->pdev; at; at = at->bus ? at->bus->self : NULL) {
		for (unsigned int i = 0; i < levels; i++)
			if (pci_state[i].dev == at)
				cycle = true;
		if (cycle)
			break;
		if (levels == ARRAY_SIZE(pci_state)) {
			truncated = true;
			break;
		}
		pci_state[levels].dev = at;
		memcpy(pci_state[levels].name, at->name, sizeof(at->name));
		pci_state[levels].name[sizeof(at->name) - 1] = 0;
		pci_state[levels].command = 0;
		errno = 0;
		pci_state[levels].result = pci_read_config_word(at, PCI_COMMAND,
							    &pci_state[levels].command);
		pci_state[levels].read_errno = errno;
		levels++;
	}
	if (levels) {
		pci_command = pci_state[0].command;
		pci_r = pci_state[0].result;
	}
	dev_debug(xhci->dev,
		 "xHCI RUN state cmd=%#x sts=%#x pages=%#x cfg=%#x iman=%#x pci=%#x/%d",
		 command, status, page_sizes, config, iman, pci_command, pci_r);
	dev_debug(xhci->dev,
		 "xHCI RUN pointers crcr=%#" FMT_H64 " dcbaa=%#" FMT_H64
		 " erst-size=%#x erst=%#" FMT_H64 " erdp=%#" FMT_H64
		 " slots=%u scratch=%u scratch-array=%#" FMT_H64 " page-size=%u",
		 crcr, dcbaap, erst_size, erst_base, erdp, xhci->max_slots,
		 xhci->scratchpad_count, xhci->scratchpad_array_dma, xhci->page_size);
	dev_debug(xhci->dev, "xHCI RUN PCI levels=%u truncated=%u cycle=%u",
		 levels, truncated, cycle);
	for (unsigned int i = 0; i < levels; i++)
		dev_debug(xhci->dev, "xHCI RUN PCI[%u] %s command=%#x rc=%d errno=%d",
			 i, pci_state[i].name, pci_state[i].command,
			 pci_state[i].result, pci_state[i].read_errno);
	errno = saved_errno;
}

typedef uint32_t(*xhci_reset_read_fn)(void*ctx,void*reg);
typedef void(*xhci_reset_write_fn)(void*ctx,void*reg,uint32_t value);
typedef int(*xhci_reset_wait_fn)(void*ctx,const char*stage,void*reg,
	uint32_t mask,uint32_t expected,unsigned timeout);
typedef int(*xhci_reset_sync_fn)(void*ctx,unsigned timeout);
typedef void(*xhci_reset_unlock_fn)(void*ctx);

typedef enum xhci_quiesce_result{
	XHCI_QUIESCED,
	XHCI_HALTED_ONLY,
	XHCI_UNREACHABLE,
}xhci_quiesce_result;

#define XHCI_WAIT_MAX_POLLS 1000000U

typedef enum xhci_wait_kind{
	XHCI_WAIT_COMMAND,
	XHCI_WAIT_STATUS,
	XHCI_WAIT_COUNTER,
}xhci_wait_kind;

typedef struct xhci_poll_io{
	void*ctx;
	xhci_reset_read_fn read;
	bool(*clock_ready)(void*ctx);
	uint64_t(*clock)(void*ctx);
	void(*relax)(void*ctx);
	uint64_t max_polls;
}xhci_poll_io;

static uint32_t xhci_poll_mmio_read(void*ctx,void*reg){
	(void)ctx;
	return mmio_read32(reg);
}

static bool xhci_poll_timer_ready(void*ctx){
	(void)ctx;
	return timer_is_initialized();
}

static uint64_t xhci_poll_timer_read(void*ctx){
	(void)ctx;
	return timer_read_milliseconds();
}

static void xhci_poll_relax(void*ctx){
	(void)ctx;
	cpu_relax();
}

static int xhci_wait32_poll(xhci_controller*xhci,const char*stage,void*reg,
	xhci_wait_kind kind,uint32_t mask,uint32_t expected,unsigned timeout_ms,
	const xhci_poll_io*io){
	uint64_t start=0,deadline=0,now;
	uint64_t polls=0;
	uint64_t max_polls;
	uint32_t value;
	bool timed;
	int r=0;
	if(!io||!io->read||!io->relax)RET(EINVAL);
	max_polls=io->max_polls?io->max_polls:XHCI_WAIT_MAX_POLLS;
	timed=io->clock_ready&&io->clock_ready(io->ctx);
	if(timed){
		if(!io->clock)RET(EINVAL);
		start=io->clock(io->ctx);
		if((uint64_t)timeout_ms>UINT64_MAX-start)RET(EOVERFLOW);
		deadline=start+timeout_ms;
	}
	for(;;){
		if(polls>=max_polls){
			r=ETIMEDOUT;
			break;
		}
		switch(kind){
			case XHCI_WAIT_COMMAND:
				value=io->read(io->ctx,reg);
				if(value==UINT32_MAX){
					r=ENODEV;
					break;
				}
				break;
			case XHCI_WAIT_STATUS:
				value=io->read(io->ctx,reg);
				if(value==UINT32_MAX){
					r=ENODEV;
					break;
				}
				break;
			case XHCI_WAIT_COUNTER:
				value=io->read(io->ctx,reg);
				break;
			default:
				r=EINVAL;
				break;
		}
		if(r||(value&mask)==expected)break;
		if(timed){
			now=io->clock(io->ctx);
			if(now<start)r=EOVERFLOW;
			else if(now>=deadline)r=ETIMEDOUT;
			if(r)break;
		}
		polls++;
		io->relax(io->ctx);
	}
	if(r){
		if(!strcmp(stage,"run"))xhci_trace_run_state(xhci);
		xhci_trace_failure(xhci,stage,r);
	}
	return r;
}

static int xhci_wait32(xhci_controller*xhci,const char*stage,void*reg,
	xhci_wait_kind kind,uint32_t mask,uint32_t expected,unsigned timeout_ms){
	const xhci_poll_io io={
		.ctx=xhci,
		.read=xhci_poll_mmio_read,
		.clock_ready=xhci_poll_timer_ready,
		.clock=xhci_poll_timer_read,
		.relax=xhci_poll_relax,
	};
	return xhci_wait32_poll(xhci,stage,reg,kind,mask,expected,timeout_ms,&io);
}

typedef struct xhci_reset_io{
	void*ctx;
	xhci_reset_read_fn read;
	xhci_reset_write_fn write;
	xhci_reset_wait_fn wait;
	xhci_reset_sync_fn sync_commands;
	xhci_reset_sync_fn sync_interrupts;
	xhci_reset_sync_fn sync_events;
	xhci_reset_unlock_fn unlock_commands;
}xhci_reset_io;

static uint32_t xhci_poll_interrupt_readers(void*ctx,void*reg){
	xhci_controller*xhci=ctx;
	(void)reg;
	return __atomic_load_n(&xhci->interrupt_readers,__ATOMIC_ACQUIRE);
}

static int xhci_reset_mmio_sync_commands(void*ctx,unsigned timeout){
	xhci_controller*xhci=ctx;
	return mutex_lock_uninterruptible_timeout(&xhci->command_lock,timeout);
}

static void xhci_reset_mmio_unlock_commands(void*ctx){
	xhci_controller*xhci=ctx;
	mutex_unlock(&xhci->command_lock);
}

static int xhci_reset_mmio_sync_interrupts(void*ctx,unsigned timeout){
	xhci_controller*xhci=ctx;
	const xhci_poll_io io={
		.ctx=xhci,
		.read=xhci_poll_interrupt_readers,
		.clock_ready=xhci_poll_timer_ready,
		.clock=xhci_poll_timer_read,
		.relax=xhci_poll_relax,
	};
	return xhci_wait32_poll(xhci,"interrupt-readers",&xhci->interrupt_readers,
		XHCI_WAIT_COUNTER,UINT32_MAX,0,timeout,&io);
}

static int xhci_reset_mmio_sync_events(void*ctx,unsigned timeout){
	xhci_controller*xhci=ctx;
	int r;
	if(!xhci)return EINVAL;
	r=mutex_lock_uninterruptible_timeout(&xhci->event_lock,timeout);
	if(r)return r;
	mutex_unlock(&xhci->event_lock);
	return 0;
}

static int xhci_close_handoff(xhci_controller*xhci){
	int r;
	if(!xhci)return EINVAL;
	r=usb_hcd_handoff_close(&xhci->hcd);
	if(!r)return 0;
	if(r!=ENODEV||xhci->hcd.bus.registered)return r;
	__atomic_store_n(&xhci->hcd.handoff_closed,true,__ATOMIC_SEQ_CST);
	return 0;
}

static xhci_quiesce_result xhci_halt_reset_sequence(xhci_controller*xhci,
	const xhci_reset_io*io,unsigned halt_timeout,unsigned reset_timeout,
	int*error_out){
	xhci_quiesce_result result=XHCI_UNREACHABLE;
	uint32_t command,status,iman;
	int r=0;
	bool submissions_locked=false,commands_locked=false;

	if(error_out)*error_out=0;
	if(!xhci||!xhci->op||!xhci->runtime||!io||!io->read||!io->write||
		!io->wait||(io->sync_commands&&!io->unlock_commands)){
		r=EINVAL;
		goto out;
	}
	xhci->dma_quiesced=false;
	r=mutex_lock_uninterruptible_timeout(&xhci->submission_lock,reset_timeout);
	if(r)goto out;
	submissions_locked=true;
	r=xhci_close_handoff(xhci);
	if(r)goto out;
	if(io->sync_commands){
		r=io->sync_commands(io->ctx,reset_timeout);
		if(r)goto out;
		commands_locked=true;
	}
	__atomic_store_n(&xhci->submissions_blocked,true,__ATOMIC_SEQ_CST);
	__atomic_store_n(&xhci->irq_quiescing,true,__ATOMIC_SEQ_CST);
	__atomic_store_n(&xhci->running,false,__ATOMIC_RELEASE);

	command=io->read(io->ctx,xhci->op);
	if(command==UINT32_MAX){
		r=ENODEV;
		goto out;
	}
	io->write(io->ctx,xhci->op,
		command&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK));
	command=io->read(io->ctx,xhci->op);
	if(command==UINT32_MAX){
		r=ENODEV;
		goto out;
	}
	if(command&(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK)){
		r=EBUSY;
		goto out;
	}
	iman=io->read(io->ctx,xhci->runtime+0x20);
	if(iman==UINT32_MAX){
		r=ENODEV;
		goto out;
	}
	io->write(io->ctx,xhci->runtime+0x20,iman&~XHCI_IMAN_ENABLE);
	iman=io->read(io->ctx,xhci->runtime+0x20);
	if(iman==UINT32_MAX){
		r=ENODEV;
		goto out;
	}
	if(iman&XHCI_IMAN_ENABLE){
		r=EBUSY;
		goto out;
	}
	if(io->sync_interrupts&&
		(r=io->sync_interrupts(io->ctx,halt_timeout))!=0)goto out;
	if(io->sync_events&&
		(r=io->sync_events(io->ctx,halt_timeout))!=0)goto out;
	r=io->wait(io->ctx,"halt",xhci->op+4,XHCI_STS_HALTED,
		XHCI_STS_HALTED,halt_timeout);
	if(r)goto out;

	status=io->read(io->ctx,xhci->op+4);
	if(status==UINT32_MAX){
		r=ENODEV;
		goto out;
	}
	if(!(status&XHCI_STS_HALTED)){
		r=EBUSY;
		goto out;
	}
	result=XHCI_HALTED_ONLY;
	command=io->read(io->ctx,xhci->op);
	if(command==UINT32_MAX){
		r=ENODEV;
		result=XHCI_UNREACHABLE;
		goto out;
	}
	io->write(io->ctx,xhci->op,
		(command&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK))|XHCI_CMD_RESET);
	r=io->wait(io->ctx,"reset",xhci->op,XHCI_CMD_RESET,0,reset_timeout);
	if(r){
		if(r==ETIMEDOUT)r=EIO;
		if(r==ENODEV)result=XHCI_UNREACHABLE;
		goto out;
	}
	r=io->wait(io->ctx,"ready-after-reset",xhci->op+4,XHCI_STS_CNR,0,
		reset_timeout);
	if(r){
		if(r==ENODEV)result=XHCI_UNREACHABLE;
		goto out;
	}
	xhci->dma_quiesced=true;
	result=XHCI_QUIESCED;
out:
	if(xhci&&result!=XHCI_QUIESCED){
		uint32_t fallback;
		xhci->dma_quiesced=false;
		__atomic_store_n(&xhci->submissions_blocked,true,__ATOMIC_SEQ_CST);
		__atomic_store_n(&xhci->irq_quiescing,true,__ATOMIC_SEQ_CST);
		__atomic_store_n(&xhci->running,false,__ATOMIC_RELEASE);
		if(io&&io->read&&io->write&&xhci->op&&xhci->runtime){
			fallback=io->read(io->ctx,xhci->op);
			if(fallback!=UINT32_MAX){
				io->write(io->ctx,xhci->op,
					fallback&~(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK));
				(void)io->read(io->ctx,xhci->op);
			}
			fallback=io->read(io->ctx,xhci->runtime+0x20);
			if(fallback!=UINT32_MAX){
				io->write(io->ctx,xhci->runtime+0x20,
					fallback&~XHCI_IMAN_ENABLE);
				(void)io->read(io->ctx,xhci->runtime+0x20);
			}
		}
	}
	if(commands_locked)io->unlock_commands(io->ctx);
	if(submissions_locked)mutex_unlock(&xhci->submission_lock);
	if(error_out)*error_out=r;
	if(r&&xhci)xhci_trace_failure(xhci,"halt-reset",r);
	return result;
}

static uint32_t xhci_reset_mmio_read(void*ctx,void*reg){
	(void)ctx;
	return mmio_read32(reg);
}

static void xhci_reset_mmio_write(void*ctx,void*reg,uint32_t value){
	(void)ctx;
	mmio_write32(reg,value);
}

static int xhci_reset_mmio_wait(void*ctx,const char*stage,void*reg,
	uint32_t mask,uint32_t expected,unsigned timeout){
	xhci_controller*xhci=ctx;
	xhci_wait_kind kind=reg==xhci->op?XHCI_WAIT_COMMAND:XHCI_WAIT_STATUS;
	return xhci_wait32(xhci,stage,reg,kind,mask,expected,timeout);
}

static xhci_quiesce_result xhci_halt_reset_timeout(xhci_controller*xhci,
	unsigned halt_timeout,unsigned reset_timeout,int*error_out){
	const xhci_reset_io io={
		.ctx=xhci,
		.read=xhci_reset_mmio_read,
		.write=xhci_reset_mmio_write,
		.wait=xhci_reset_mmio_wait,
		.sync_commands=xhci_reset_mmio_sync_commands,
		.sync_interrupts=xhci_reset_mmio_sync_interrupts,
		.sync_events=xhci_reset_mmio_sync_events,
		.unlock_commands=xhci_reset_mmio_unlock_commands,
	};
	return xhci_halt_reset_sequence(xhci,&io,halt_timeout,reset_timeout,
		error_out);
}

typedef void(*xhci_memory_release_fn)(void*ctx,xhci_controller*xhci);

static void xhci_release_controller_memory_real(void*ctx,xhci_controller*xhci){
	(void)ctx;
	xhci_free_controller_memory(xhci);
}

static void xhci_mark_retained(xhci_controller*xhci,bool clear_master){
	bool was_retained;
	if(!xhci)return;
	was_retained=__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE);
	__atomic_store_n(&xhci->dma_quiesced,false,__ATOMIC_RELEASE);
	__atomic_store_n(&xhci->dma_retained,true,__ATOMIC_RELEASE);
	__atomic_store_n(&xhci->dead,true,__ATOMIC_RELEASE);
	__atomic_store_n(&xhci->submissions_blocked,true,__ATOMIC_SEQ_CST);
	__atomic_store_n(&xhci->irq_quiescing,true,__ATOMIC_SEQ_CST);
	__atomic_store_n(&xhci->running,false,__ATOMIC_RELEASE);
	__atomic_store_n(&xhci->hcd.handoff_closed,true,__ATOMIC_SEQ_CST);
	if(clear_master&&xhci->pdev)pci_clear_master(xhci->pdev);
	if(!xhci->pdev&&!was_retained)
		log_warn("xHCI: DMA retained, controller not quiesced");
}

static void xhci_record_quiesce_result(xhci_controller*xhci,
	xhci_quiesce_result result,bool clear_master){
	if(!xhci)return;
	if(result==XHCI_QUIESCED){
		__atomic_store_n(&xhci->dma_quiesced,true,__ATOMIC_RELEASE);
		__atomic_store_n(&xhci->dma_retained,false,__ATOMIC_RELEASE);
		__atomic_store_n(&xhci->dead,false,__ATOMIC_RELEASE);
		return;
	}
	xhci_mark_retained(xhci,clear_master);
}

static void xhci_release_controller_memory(xhci_controller*xhci,
	xhci_memory_release_fn release,void*ctx){
	if(!xhci||!release||!__atomic_load_n(&xhci->dma_quiesced,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE))return;
	release(ctx,xhci);
}

static bool xhci_force_32bit_dma(const pci_dev*pdev){
	if(!pdev||pdev->vendor!=PCI_VENDOR_ID_ASMEDIA)return false;
	switch(pdev->device){
		case 0x1142:
		case 0x1242:
		case 0x2142:
		case 0x3242:return true;
		default:return false;
	}
}

static int xhci_configure_dma_mask(xhci_controller *xhci)
{
	device *dev = xhci->dev;
	uint64_t mask = UINT32_MAX;
	int r;

	if (!xhci->force_32bit_dma && (xhci->hcc_params & BIT(0)))
		mask = UINT64_MAX;
	r = dma_set_mask(dev, MIN(dev->dma_mask ?: UINT64_MAX, mask));
	if (r)
		return r;
	return dma_set_coherent_mask(dev,
		MIN(dev->coherent_dma_mask ?: UINT64_MAX, mask));
}

static bool xhci_trb_overfetch(const pci_dev*pdev){
	if(!pdev)return false;
	if(pdev->vendor==PCI_VENDOR_ID_VIA&&pdev->device==0x3483)return true;
	return pdev->vendor==PCI_VENDOR_ID_ZHAOXIN&&(pdev->device==0x9202||pdev->device==0x9203);
}

static uint8_t xhci_endpoint_interval_limit(const pci_dev*pdev){
	if(!pdev)return 15;
	if(pdev->vendor==PCI_VENDOR_ID_TI&&pdev->device==0x8241)return 6;
	if(
		(pdev->vendor==PCI_VENDOR_ID_AMD&&
		(pdev->device==0x13ed||pdev->device==0x13ee||pdev->device==0x148c||pdev->device==0x15d4||
		pdev->device==0x15d5||pdev->device==0x15e0||pdev->device==0x15e1||pdev->device==0x15e5))||
		(pdev->vendor==PCI_VENDOR_ID_ATI&&pdev->device==0x7316)
	)return 8;
	return 15;
}

static void write64(void*reg,uint64_t value){
	mmio_write32(reg,(uint32_t)value);
	mmio_write32((uint8_t*)reg+4,(uint32_t)(value>>32));
}

static bool xhci_irq_read_allowed(xhci_controller*xhci){
	return xhci&&__atomic_load_n(&xhci->running,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&xhci->irq_quiescing,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&xhci->dead,__ATOMIC_ACQUIRE);
}

static bool xhci_irq_handler(unsigned irq,void*arg){
	xhci_controller*xhci=arg;
	uint32_t status;
	uint32_t iman;
	uint32_t pending;
	(void)irq;
	if(unlikely(!xhci||!xhci->op||!xhci->runtime))return false;
	__atomic_add_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
	if(!xhci_irq_read_allowed(xhci)){
		__atomic_sub_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
		return false;
	}
	status=mmio_read32(xhci->op+4);
	iman=mmio_read32(xhci->runtime+0x20);
	if(status==UINT32_MAX||iman==UINT32_MAX){
		xhci_mark_retained(xhci,false);
		__atomic_sub_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
		return true;
	}
	pending=status&XHCI_STS_IRQ_MASK;
	if(!(pending||(iman&XHCI_IMAN_PENDING))){
		bool handled=xhci->pdev&&xhci->pdev->irq_mode!=PCI_IRQ_LEGACY;
		__atomic_sub_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
		return handled;
	}
	if(pending)mmio_write32(xhci->op+4,pending);
	if(iman&XHCI_IMAN_PENDING)mmio_write32(xhci->runtime+0x20,(iman&XHCI_IMAN_ENABLE)|XHCI_IMAN_PENDING);
	if(!__atomic_load_n(&xhci->hcd.handoff_closed,__ATOMIC_SEQ_CST))
		usb_hcd_notify_event(&xhci->hcd,!!(pending&XHCI_STS_PORT_CHANGE));
	__atomic_sub_fetch(&xhci->interrupt_readers,1,__ATOMIC_SEQ_CST);
	return true;
}

static int xhci_legacy_handoff(xhci_controller*xhci){
	unsigned offset=((xhci->hcc_params>>16)&0xffffU)*4U;
	unsigned seen=0;
	while(offset&&seen++<64U){
		uint32_t header;
		unsigned next;
		unsigned id;
		if(offset>xhci->length-4)RET(EPROTO);
		header=mmio_read32(xhci->base+offset);
		id=header&0xffU;
		next=((header>>8)&0xffU)*4U;
		if(id==1){
			if(
				xhci->pdev&&
				((xhci->pdev->vendor==PCI_VENDOR_ID_TI&&xhci->pdev->device==0x8241)||
				(xhci->pdev->vendor==PCI_VENDOR_ID_RENESAS&&xhci->pdev->device==0x0014))
			){
				header=(header|XHCI_LEGACY_OS_OWNED)&
					~XHCI_LEGACY_BIOS_OWNED;
				mmio_write32(xhci->base+offset,header);
			}
			mmio_write8(xhci->base+offset+3,1);
			for(unsigned tries=0;mmio_read8(xhci->base+offset+2)&&tries<100;tries++)
				usb_hcd_delay_ms(10);
			if(mmio_read8(xhci->base+offset+2)){
				header=mmio_read32(xhci->base+offset);
				mmio_write32(xhci->base+offset,(header|XHCI_LEGACY_OS_OWNED)&~XHCI_LEGACY_BIOS_OWNED);
			}
			if(offset<=xhci->length-8){
				uint32_t control=mmio_read32(xhci->base+offset+4);
				control&=XHCI_LEGACY_DISABLE_SMI;
				mmio_write32(xhci->base+offset+4,control|XHCI_LEGACY_SMI_EVENTS);
			}
		}
		if(!next){
			offset=0;
			break;
		}
		if(next<4||offset>xhci->length-next)RET(EPROTO);
		offset+=next;
	}
	if(offset)RET(ELOOP);
	return 0;
}

static xhci_quiesce_result xhci_halt_reset(xhci_controller*xhci,int*error_out){
	return xhci_halt_reset_timeout(xhci,XHCI_MAX_HALT_MS,
		XHCI_RESET_LONG_MS,error_out);
}

static int xhci_start(usb_hcd*hcd);

#if defined(CONFIG_FULL_SELFTEST)
#define XHCI_TEST_DMA_FREE_COUNT 5U

typedef struct xhci_reset_fixture{
	uint32_t*regs;
	xhci_controller*xhci;
	bool reset_timeout;
	bool cnr_timeout;
	bool reset_seen;
	bool command_lost_on_reset;
	bool status_lost_on_reset;
	bool lose_halt;
	bool status_lost_after_halt;
	bool command_lost_after_halt;
	bool command_drain_seen;
	bool irq_drain_seen;
	bool event_drain_seen;
	bool submission_gate_held;
	bool reset_before_event_drain;
	bool command_drain_timeout;
	bool irq_drain_timeout;
	bool event_drain_timeout;
	uint32_t iman_last_write;
	uint64_t clock_ms;
	unsigned poll_reads;
	unsigned free_calls;
	unsigned dma_frees;
	bool timer_ready;
	xhci_poll_io poll;
}xhci_reset_fixture;

static uint32_t xhci_reset_fixture_read(void*ctx,void*reg){
	xhci_reset_fixture*fixture=ctx;
	if(reg==fixture->regs)return fixture->regs[0];
	if(reg==fixture->regs+8)return fixture->regs[8];
	return fixture->regs[1];
}

static void xhci_reset_fixture_write(void*ctx,void*reg,uint32_t value){
	xhci_reset_fixture*fixture=ctx;
	if(reg==fixture->regs+8){
		fixture->iman_last_write=value;
		fixture->regs[8]=value&~XHCI_IMAN_PENDING;
		return;
	}
	if(reg!=fixture->regs)return;
	fixture->regs[0]=value;
	if(value&XHCI_CMD_RESET){
		fixture->reset_seen=true;
		if(!fixture->event_drain_seen)fixture->reset_before_event_drain=true;
		if(fixture->command_lost_on_reset){
			fixture->regs[0]=UINT32_MAX;
			return;
		}
		if(fixture->reset_timeout)return;
		fixture->regs[0]&=~XHCI_CMD_RESET;
		fixture->regs[1]=XHCI_STS_HALTED;
		if(fixture->cnr_timeout)fixture->regs[1]|=XHCI_STS_CNR;
		if(fixture->status_lost_on_reset)fixture->regs[1]=UINT32_MAX;
	}
}

static uint32_t xhci_reset_fixture_poll_read(void*ctx,void*reg){
	xhci_reset_fixture*fixture=ctx;
	fixture->poll_reads++;
	return xhci_reset_fixture_read(ctx,reg);
}

static bool xhci_reset_fixture_clock_ready(void*ctx){
	return ((xhci_reset_fixture*)ctx)->timer_ready;
}

static uint64_t xhci_reset_fixture_clock(void*ctx){
	xhci_reset_fixture*fixture=ctx;
	return fixture->clock_ms++;
}

static void xhci_reset_fixture_relax(void*ctx){
	(void)ctx;
}

static int xhci_reset_fixture_wait(void*ctx,const char*stage,void*reg,
	uint32_t mask,uint32_t expected,unsigned timeout){
	xhci_reset_fixture*fixture=ctx;
	xhci_wait_kind kind=reg==fixture->regs?XHCI_WAIT_COMMAND:XHCI_WAIT_STATUS;
	int r;
	r=xhci_wait32_poll(fixture->xhci,stage,reg,kind,mask,expected,timeout,
		&fixture->poll);
	if(!r&&!strcmp(stage,"halt")){
		if(fixture->lose_halt)fixture->regs[1]=0;
		if(fixture->status_lost_after_halt)fixture->regs[1]=UINT32_MAX;
		if(fixture->command_lost_after_halt)fixture->regs[0]=UINT32_MAX;
	}
	return r;
}

static int xhci_reset_fixture_sync_commands(void*ctx,unsigned timeout){
	xhci_reset_fixture*fixture=ctx;
	int lock_result;
	(void)timeout;
	lock_result=mutex_trylock(&fixture->xhci->submission_lock);
	fixture->submission_gate_held=lock_result!=0;
	if(!lock_result)mutex_unlock(&fixture->xhci->submission_lock);
	fixture->command_drain_seen=__atomic_load_n(
		&fixture->xhci->hcd.handoff_closed,__ATOMIC_SEQ_CST);
	if(fixture->command_drain_timeout)return ETIMEDOUT;
	return fixture->command_drain_seen?0:EBUSY;
}

static int xhci_reset_fixture_sync_interrupts(void*ctx,unsigned timeout){
	xhci_reset_fixture*fixture=ctx;
	(void)timeout;
	fixture->irq_drain_seen=__atomic_load_n(
		&fixture->xhci->irq_quiescing,__ATOMIC_SEQ_CST);
	if(fixture->irq_drain_timeout)return ETIMEDOUT;
	return fixture->irq_drain_seen?0:EBUSY;
}

static int xhci_reset_fixture_sync_events(void*ctx,unsigned timeout){
	xhci_reset_fixture*fixture=ctx;
	(void)timeout;
	fixture->event_drain_seen=true;
	return fixture->event_drain_timeout?ETIMEDOUT:0;
}

static void xhci_reset_fixture_unlock_commands(void*ctx){
	(void)ctx;
}

static void xhci_reset_fixture_free(void*ctx,xhci_controller*xhci){
	xhci_reset_fixture*fixture=ctx;
	(void)xhci;
	fixture->free_calls++;
	fixture->dma_frees+=XHCI_TEST_DMA_FREE_COUNT;
}

static bool xhci_reset_selftest_check(bool condition,const char*description,
	unsigned*passed,unsigned*failed){
	if(condition)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: %s",description);
	}
	return condition;
}

static int xhci_reset_selftest(void){
	uint32_t regs[9];
	xhci_controller xhci={
		.op=(uint8_t*)regs,
		.runtime=(uint8_t*)regs,
		.dma_quiesced=false,
	};
	xhci_controller outcome;
	pci_dev *dummy_pdev;
	xhci_reset_fixture fixture={.regs=regs,.xhci=&xhci,.timer_ready=true};
	xhci_reset_io io={
		.ctx=&fixture,
		.read=xhci_reset_fixture_read,
		.write=xhci_reset_fixture_write,
		.wait=xhci_reset_fixture_wait,
		.sync_commands=xhci_reset_fixture_sync_commands,
		.sync_interrupts=xhci_reset_fixture_sync_interrupts,
		.sync_events=xhci_reset_fixture_sync_events,
		.unlock_commands=xhci_reset_fixture_unlock_commands,
	};
	unsigned passed=0,failed=0;
	dummy_pdev = calloc(1, sizeof(*dummy_pdev));
	if (!dummy_pdev)
		RET(ENOMEM);
	mutex_init(&xhci.submission_lock,"xhci-reset-selftest");
	mutex_init(&xhci.command_lock,"xhci-reset-selftest");
	mutex_init(&xhci.event_lock,"xhci-reset-selftest");
	const xhci_quiesce_result outcomes[]={
		XHCI_QUIESCED,XHCI_HALTED_ONLY,XHCI_UNREACHABLE,
	};
	int error;
	xhci_quiesce_result result;
	fixture.poll=(xhci_poll_io){
		.ctx=&fixture,
		.read=xhci_reset_fixture_poll_read,
		.clock_ready=xhci_reset_fixture_clock_ready,
		.clock=xhci_reset_fixture_clock,
		.relax=xhci_reset_fixture_relax,
	};
	xhci.hcd.handoff_closed=true;
	regs[1]=XHCI_STS_EVENT_INTERRUPT;
	regs[8]=XHCI_IMAN_PENDING;
	bool irq_handled=xhci_irq_handler(0,&xhci);
	xhci_reset_selftest_check(!irq_handled&&!xhci.interrupt_readers,
		"stop IRQ MMIO reads after quiesce begins",&passed,&failed);
	xhci.hcd.handoff_closed=false;

	regs[0]=XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK|BIT(18);
	regs[1]=XHCI_STS_HALTED|XHCI_STS_CNR;
	regs[8]=XHCI_IMAN_ENABLE|XHCI_IMAN_PENDING;
	result=xhci_halt_reset_sequence(&xhci,&io,32,100,&error);
	xhci_reset_selftest_check(fixture.reset_seen,"issue HCRST while CNR is set",
		&passed,&failed);
	xhci_reset_selftest_check(result==XHCI_QUIESCED&&!error&&
		!(regs[0]&(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK|
		XHCI_CMD_RESET))&&!(regs[1]&XHCI_STS_CNR),
		"complete halt, reset and CNR sequence",&passed,&failed);
	xhci_reset_selftest_check(regs[0]&BIT(18),"preserve reserved command bits",
		&passed,&failed);
	xhci_reset_selftest_check(!(fixture.iman_last_write&XHCI_IMAN_ENABLE)&&
		!(regs[8]&XHCI_IMAN_ENABLE),"disable interrupter before reset",
		&passed,&failed);
	xhci_reset_selftest_check(xhci.dma_quiesced&&xhci.irq_quiescing&&
		xhci.submissions_blocked&&xhci.hcd.handoff_closed&&
		fixture.command_drain_seen&&fixture.irq_drain_seen&&
		fixture.event_drain_seen&&!fixture.reset_before_event_drain,
		"quiesce DMA, IRQ, events and submissions on reset",
		&passed,&failed);
	xhci_reset_selftest_check(fixture.submission_gate_held&&
		!mutex_is_locked(&xhci.submission_lock),
		"hold submission admission through reset sequencing",
		&passed,&failed);

	fixture.command_drain_timeout=true;
	regs[0]=XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=XHCI_IMAN_ENABLE;
	fixture.reset_seen=false;
	xhci.dma_quiesced=true;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&
		error==ETIMEDOUT&&!fixture.reset_seen&&!xhci.dma_quiesced&&
		!(regs[0]&(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK))&&
		!(regs[8]&XHCI_IMAN_ENABLE),
		"fail closed when command submission drain times out",
		&passed,&failed);
	fixture.command_drain_timeout=false;

	fixture.irq_drain_timeout=true;
	regs[0]=XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=XHCI_IMAN_ENABLE;
	fixture.reset_seen=false;
	xhci.dma_quiesced=true;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&
		error==ETIMEDOUT&&!fixture.reset_seen&&!xhci.dma_quiesced&&
		!(regs[0]&(XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK))&&
		!(regs[8]&XHCI_IMAN_ENABLE),
		"fail closed when IRQ readers do not drain",
		&passed,&failed);
	fixture.irq_drain_timeout=false;

	fixture.event_drain_timeout=true;
	fixture.event_drain_seen=false;
	regs[0]=XHCI_CMD_RUN|XHCI_CMD_INTERRUPT_MASK;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=XHCI_IMAN_ENABLE;
	fixture.reset_seen=false;
	xhci.dma_quiesced=true;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&
		error==ETIMEDOUT&&!fixture.reset_seen&&!xhci.dma_quiesced,
		"fail closed when event consumers do not drain",
		&passed,&failed);
	fixture.event_drain_timeout=false;

	regs[0]=0;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	xhci.dma_quiesced=true;
	xhci.dma_retained=false;
	xhci.dead=false;
	fixture.reset_seen=false;
	fixture.reset_timeout=true;
	result=xhci_halt_reset_sequence(&xhci,&io,5,1,&error);
	xhci_reset_selftest_check(error==EIO,"report reset timeout distinctly",
		&passed,&failed);
	xhci_reset_selftest_check(result==XHCI_HALTED_ONLY&&!xhci.dma_quiesced,
		"retain DMA safety on reset timeout",
		&passed,&failed);

	fixture.reset_timeout=false;
	fixture.cnr_timeout=true;
	regs[0]=0;
	regs[1]=XHCI_STS_HALTED|XHCI_STS_CNR;
	regs[8]=0;
	xhci.dma_quiesced=true;
	fixture.reset_seen=false;
	result=xhci_halt_reset_sequence(&xhci,&io,32,5,&error);
	xhci_reset_selftest_check(fixture.reset_seen,"finish reset before CNR wait",
		&passed,&failed);
	xhci_reset_selftest_check(result==XHCI_HALTED_ONLY&&error==ETIMEDOUT,
		"report distinct CNR timeout",
		&passed,&failed);
	xhci_reset_selftest_check(!xhci.dma_quiesced,"retain DMA safety on ready timeout",
		&passed,&failed);

	fixture.cnr_timeout=false;
	fixture.lose_halt=true;
	regs[0]=0;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	fixture.reset_seen=false;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&error==EBUSY&&
		!fixture.reset_seen,
		"reject HCRST when HCH clears before reset",&passed,&failed);

	fixture.lose_halt=false;
	fixture.status_lost_after_halt=true;
	regs[0]=0;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	fixture.reset_seen=false;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&error==ENODEV&&
		!fixture.reset_seen,
		"reject inaccessible status before HCRST",&passed,&failed);

	fixture.status_lost_after_halt=false;
	fixture.command_lost_after_halt=true;
	regs[0]=0;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	fixture.reset_seen=false;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&error==ENODEV&&
		!fixture.reset_seen,
		"reject inaccessible command before HCRST",&passed,&failed);

	regs[0]=UINT32_MAX;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	fixture.command_lost_after_halt=false;
	fixture.cnr_timeout=false;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(error==ENODEV,"report an inaccessible command register",
		&passed,&failed);
	regs[0]=0;
	regs[1]=UINT32_MAX;
	regs[2]=0;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(error==ENODEV,"report an inaccessible status register",
		&passed,&failed);

	fixture.command_lost_on_reset=true;
	regs[0]=0;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	fixture.reset_seen=false;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&error==ENODEV&&
		fixture.reset_seen,"fail closed on lost command after HCRST",
		&passed,&failed);

	fixture.command_lost_on_reset=false;
	fixture.status_lost_on_reset=true;
	regs[0]=0;
	regs[1]=XHCI_STS_HALTED;
	regs[8]=0;
	fixture.reset_seen=false;
	result=xhci_halt_reset_sequence(&xhci,&io,5,5,&error);
	xhci_reset_selftest_check(result==XHCI_UNREACHABLE&&error==ENODEV&&
		fixture.reset_seen,"fail closed on lost status after HCRST",
		&passed,&failed);
	fixture.status_lost_on_reset=false;

	{
		xhci_controller retry={
			.op=(uint8_t*)regs,
			.runtime=(uint8_t*)regs,
			.dma_retained=true,
			.dead=true,
		};
		mutex_init(&retry.submission_lock,"xhci-reset-selftest");
		mutex_init(&retry.command_lock,"xhci-reset-selftest");
		mutex_init(&retry.event_lock,"xhci-reset-selftest");
		fixture.xhci=&retry;
		fixture.reset_seen=false;
		fixture.event_drain_seen=false;
		fixture.reset_before_event_drain=false;
		regs[0]=0;
		regs[1]=XHCI_STS_HALTED|XHCI_STS_CNR;
		regs[8]=0;
		result=xhci_halt_reset_sequence(&retry,&io,5,5,&error);
		xhci_record_quiesce_result(&retry,result,false);
		xhci_reset_selftest_check(result==XHCI_QUIESCED&&
			!retry.dma_retained&&!retry.dead&&retry.dma_quiesced,
			"retry retained controller after MMIO recovers",
			&passed,&failed);
		fixture.xhci=&xhci;
	}

	fixture.timer_ready=true;
	fixture.clock_ms=UINT64_MAX-1U;
	fixture.poll_reads=0;
	regs[1]=0;
	error=xhci_wait32_poll(&xhci,"deadline-overflow",regs+1,
		XHCI_WAIT_STATUS,XHCI_STS_HALTED,XHCI_STS_HALTED,5,&fixture.poll);
	xhci_reset_selftest_check(error==EOVERFLOW&&!fixture.poll_reads,
		"reject overflowed poll deadline before polling",&passed,&failed);
	fixture.timer_ready=false;
	fixture.poll.max_polls=3;
	fixture.poll_reads=0;
	regs[1]=0;
	error=xhci_wait32_poll(&xhci,"bounded-poll",regs+1,
		XHCI_WAIT_STATUS,XHCI_STS_HALTED,XHCI_STS_HALTED,5,&fixture.poll);
	xhci_reset_selftest_check(error==ETIMEDOUT&&fixture.poll_reads==3,
		"bound polling when no clock is available",&passed,&failed);
	fixture.poll.max_polls=0;
	regs[0]=UINT32_MAX;
	fixture.poll_reads=0;
	error=xhci_wait32_poll(&xhci,"command-unreachable",regs,
		XHCI_WAIT_COMMAND,XHCI_CMD_RESET,0,5,&fixture.poll);
	xhci_reset_selftest_check(error==ENODEV&&fixture.poll_reads==1,
		"reject all-ones command MMIO",&passed,&failed);
	regs[1]=UINT32_MAX;
	fixture.poll_reads=0;
	error=xhci_wait32_poll(&xhci,"status-unreachable",regs+1,
		XHCI_WAIT_STATUS,XHCI_STS_HALTED,0,5,&fixture.poll);
	xhci_reset_selftest_check(error==ENODEV&&fixture.poll_reads==1,
		"reject all-ones status MMIO",&passed,&failed);

	for(unsigned i=0;i<ARRAY_SIZE(outcomes);i++){
		unsigned pci_object_frees=0;
		memzero(&outcome,sizeof(outcome));
		outcome.pdev = dummy_pdev;
		outcome.hcd.data=&outcome;
		fixture.free_calls=0;
		fixture.dma_frees=0;
		xhci_record_quiesce_result(&outcome,outcomes[i],false);
		xhci_release_controller_memory(&outcome,xhci_reset_fixture_free,
			&fixture);
		xhci_reset_selftest_check(fixture.dma_frees==
			(outcomes[i]==XHCI_QUIESCED?XHCI_TEST_DMA_FREE_COUNT:0)&&
			fixture.free_calls==(outcomes[i]==XHCI_QUIESCED?1U:0U),
			"free DMA only after complete quiesce",&passed,&failed);
		xhci_reset_selftest_check(outcome.dma_quiesced==
			(outcomes[i]==XHCI_QUIESCED)&&
			outcome.dead==(outcomes[i]!=XHCI_QUIESCED)&&
			outcome.dma_retained==(outcomes[i]!=XHCI_QUIESCED),
			"set dead and retained for incomplete quiesce",
			&passed,&failed);
		if(outcomes[i]!=XHCI_QUIESCED){
			xhci_reset_selftest_check(xhci_start(&outcome.hcd)==EIO,
				"reject start after permanent retention",&passed,&failed);
			if(!xhci_pci_should_retain(&outcome))pci_object_frees++;
			xhci_reset_selftest_check(xhci_pci_should_retain(&outcome)&&
				!pci_object_frees,
				"retain PCI controller on remove after failure",
				&passed,&failed);
				xhci_reset_selftest_check(xhci_pci_remove_retains(&outcome)&&
					xhci_pci_should_retain(&outcome),
					"PCI remove keeps retained controller and DMA",
					&passed,&failed);
			xhci_reset_selftest_check(xhci_controller_destroy(&outcome)==EIO,
				"retain controller object during destroy",&passed,&failed);
		}else xhci_reset_selftest_check(!xhci_pci_should_retain(&outcome),
			"allow PCI controller release after quiesce",&passed,&failed);
	}
	{
		xhci_controller retry={
			.op=(uint8_t*)regs,
			.runtime=(uint8_t*)regs,
			.pdev = dummy_pdev,
			.dma_retained=true,
			.dead=true,
		};
		mutex_init(&retry.submission_lock,"xhci-reset-selftest");
		mutex_init(&retry.command_lock,"xhci-reset-selftest");
		mutex_init(&retry.event_lock,"xhci-reset-selftest");
		fixture.xhci=&retry;
		fixture.reset_seen=false;
		fixture.event_drain_seen=false;
		fixture.reset_before_event_drain=false;
		regs[0]=0;
		regs[1]=XHCI_STS_HALTED|XHCI_STS_CNR;
		regs[8]=0;
		result=xhci_halt_reset_sequence(&retry,&io,5,5,&error);
		xhci_record_quiesce_result(&retry,result,false);
		fixture.free_calls=0;
		fixture.dma_frees=0;
		xhci_release_controller_memory(&retry,xhci_reset_fixture_free,&fixture);
		xhci_reset_selftest_check(result==XHCI_QUIESCED&&
			!retry.dma_retained&&!retry.dead&&retry.dma_quiesced&&
			fixture.free_calls==1U,
			"retry and release recovered retained controller",
			&passed,&failed);
		fixture.xhci=&xhci;
	}
	log_info("xHCI reset self test done: %u passed, %u failed",passed,failed);
	free(dummy_pdev);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(xhci_reset,"xhci-reset",
	"xHCI halt, reset and controller-ready sequencing",xhci_reset_selftest,
	SELFTEST_DEFAULT);
#endif

static int xhci_program(xhci_controller*xhci){
	uint32_t page_sizes=mmio_read32(xhci->op+8);
	unsigned page_bit=PAGE_SIZE_BITS-12;
	if(page_bit>=16||!(page_sizes&BIT(page_bit)))RET(ENOTSUP);
	xhci->dma_quiesced=false;
	write64(xhci->op+0x18,xhci->command_ring.dma|1U);
	write64(xhci->op+0x30,xhci->dcbaa_dma);
	mmio_write32(xhci->op+0x38,(mmio_read32(xhci->op+0x38)&~0xffU)|xhci->max_slots);
	mmio_write32(xhci->op+4,XHCI_STS_IRQ_MASK);
	mmio_write32(xhci->runtime+0x20,XHCI_IMAN_PENDING);
	mmio_write32(xhci->runtime+0x28,1);
	write64(xhci->runtime+0x30,xhci->erst_dma);
	write64(xhci->runtime+0x38,xhci->event_ring.dma|BIT(3));
	mem_barrier();
	mmio_write32(xhci->op,mmio_read32(xhci->op)|XHCI_CMD_RUN);
	CHKRET(xhci_wait32(xhci, "run",
			   xhci->op + 4, XHCI_WAIT_STATUS,XHCI_STS_HALTED,0,1000));
	if(mmio_read32(xhci->op+4)&XHCI_STS_FATAL)RET(EIO);
	__atomic_store_n(&xhci->irq_quiescing,false,__ATOMIC_RELEASE);
	xhci->running=true;
	for(unsigned port=1;port<=xhci->max_ports;port++){
		uint8_t*reg=xhci->op+0x400+(port-1U)*0x10;
		uint32_t value=XHCI_PORT_NEUTRAL(mmio_read32(reg));
		mmio_write32(reg,value|XHCI_PORT_POWER);
	}
	usb_hcd_delay_ms(20);
	return 0;
}

static void xhci_enable_interrupts(xhci_controller*xhci){
	if(unlikely(!xhci||!xhci->op||!xhci->runtime))return;
	mmio_write32(xhci->op+4,XHCI_STS_IRQ_MASK);
	mmio_write32(xhci->runtime+0x20,XHCI_IMAN_PENDING|XHCI_IMAN_ENABLE);
	mmio_write32(xhci->op,mmio_read32(xhci->op)|XHCI_CMD_INTERRUPT_ENABLE);
}

static int xhci_start(usb_hcd*hcd){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_quiesce_result result;
	uint32_t hcs2;
	int r;
	if(unlikely(!xhci))RET(EINVAL);
	if(__atomic_load_n(&xhci->dead,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE))RET(EIO);
	if(unlikely(!xhci->base))RET(EINVAL);
	r = xhci_legacy_handoff(xhci);
	if (r) {
		xhci_quiesce_result quiesce_result;
		int quiesce_error=0;
		xhci_trace_failure(xhci, "legacy-handoff", r);
		quiesce_result=xhci_halt_reset(xhci,&quiesce_error);
		xhci_record_quiesce_result(xhci,quiesce_result,true);
		return r;
	}
	result=xhci_halt_reset(xhci,&r);
	xhci_record_quiesce_result(xhci,result,true);
	if(result!=XHCI_QUIESCED)return r?r:EIO;
	hcs2=mmio_read32(xhci->base+8);
	xhci->scratchpad_count=((hcs2>>27)&0x1fU)|((hcs2>>16)&0x3e0U);
	r = xhci_alloc_controller_memory(xhci);
	if (r) {
		xhci_trace_failure(xhci, "dma-memory", r);
		return r;
	}
	if((r=xhci_program(xhci))!=0){
		int quiesce_error=0;
		result=xhci_halt_reset(xhci,&quiesce_error);
		xhci_record_quiesce_result(xhci,result,true);
		if(result==XHCI_QUIESCED)
			xhci_release_controller_memory(xhci,
				xhci_release_controller_memory_real,NULL);
		return r;
	}
	__atomic_store_n(&xhci->submissions_blocked,false,__ATOMIC_RELEASE);
	__atomic_store_n(&xhci->hcd.handoff_closed,false,__ATOMIC_RELEASE);
	return 0;
}

static void xhci_stop(usb_hcd*hcd){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_quiesce_result result;
	int r=0;
	if(!xhci)return;
	if(__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->dead,__ATOMIC_ACQUIRE))return;
	if(__atomic_load_n(&xhci->dma_quiesced,__ATOMIC_ACQUIRE))return;
	result=xhci_halt_reset(xhci,&r);
	xhci_record_quiesce_result(xhci,result,true);
	if(result==XHCI_QUIESCED)
		xhci_release_controller_memory(xhci,
			xhci_release_controller_memory_real,NULL);
}

int xhci_reset_root_port(xhci_controller*xhci,unsigned port,usb_speed*speed){
	uint8_t*reg;
	uint32_t value;
	unsigned id;
	if(unlikely(!port||port>xhci->max_ports))RET(EINVAL);
	reg=xhci->op+0x400+(port-1U)*0x10;
	value=mmio_read32(reg);
	if(!(value&XHCI_PORT_CCS))RET(ENODEV);
	value=XHCI_PORT_NEUTRAL(value);
	mmio_write32(reg,value|XHCI_PORT_POWER|XHCI_PORT_RESET);
	CHKRET(usb_hcd_wait32(reg,XHCI_PORT_RESET,0,500));
	usb_hcd_delay_ms(10);
	value=mmio_read32(reg);
	if((value&(XHCI_PORT_CCS|XHCI_PORT_PED))!=(XHCI_PORT_CCS|XHCI_PORT_PED))RET(ENODEV);
	id=XHCI_PORT_SPEED(value);
	if(speed&&(*speed=xhci_speed_from_id(xhci,port,id))==USB_SPEED_UNKNOWN)
		RET(EPROTO);
	mmio_write32(reg,XHCI_PORT_NEUTRAL(value)|XHCI_PORT_CHANGE_MASK);
	return 0;
}

static int xhci_reset_device(usb_hcd*hcd,usb_device*udev){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev;
	unsigned locked=0;
	int r;
	if(unlikely(!xhci||!udev))RET(EINVAL);
	if(!udev->parent&&(r=xhci_reset_root_port(xhci,udev->port,NULL))!=0)return r;
	if(!(xdev=udev->hcd_data)){
		CHKRET(xhci_alloc_device(xhci,udev));
		xdev=udev->hcd_data;
		return xhci_address_device(xhci,xdev,true);
	}
	if(!udev->registered)return xhci_address_device(xhci,xdev,true);
	for(unsigned i=1;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++){
		if((r=mutex_lock_uninterruptible(&xdev->endpoints[i].transfer_lock))!=0)goto unlock;
		locked++;
	}
	r=xhci_command(xhci,0,0,XHCI_TRB_TYPE(XHCI_TRB_RESET_DEVICE)|((uint32_t)xdev->slot_id<<24),NULL);
	if(!r)for(unsigned i=2;i<XHCI_MAX_ENDPOINT_CONTEXTS;i++){
		xhci_endpoint*ep=&xdev->endpoints[i];
		xhci_clear_endpoint_state(xhci,ep);
	}
	if(!r)
		r=xhci_address_device(xhci,xdev,false);
	unlock:
	while(locked)mutex_unlock(&xdev->endpoints[locked--].transfer_lock);
	return r;
}

static void xhci_release_device(usb_hcd*hcd,usb_device*udev){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	if(xhci)xhci_free_usb_device(xhci,udev);
}

static int xhci_hub_configure(
	usb_hcd*hcd,usb_device*udev,unsigned ports,
	unsigned tt_think_time,bool multi_tt
){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	xhci_device*xdev=udev?udev->hcd_data:NULL;
	if(unlikely(!xhci||!xdev))RET(ENODEV);
	return xhci_configure_hub(xhci,xdev,ports,tt_think_time,multi_tt);
}

static int xhci_hcd_scan_ports(usb_hcd*hcd){
	xhci_controller*xhci=hcd?hcd->data:NULL;
	return xhci_scan_ports(xhci);
}

static const usb_hcd_ops xhci_ops={
	.start=xhci_start,
	.stop=xhci_stop,
	.submit_urb=xhci_submit_urb,
	.reset_device=xhci_reset_device,
	.configure_hub=xhci_hub_configure,
	.scan_ports=xhci_hcd_scan_ports,
	.alloc_streams=xhci_alloc_streams,
	.free_streams=xhci_free_streams,
	.free_device=xhci_release_device,
	.parallel_urbs=true,
};

int xhci_controller_init(
	xhci_controller*xhci,device*dev,pci_dev*pdev,
	void*base,size_t length,const char*name
){
	uint32_t hcs1;
	uint32_t capreg;
	uint32_t dboff;
	uint32_t rtsoff;
	uint32_t irq_flags;
	size_t doorbell_bytes;
	unsigned caplength;
	int r;
	if(unlikely(!xhci))RET(EINVAL);
	memzero(xhci,sizeof(*xhci));
	/* No controller DMA exists until start programs the reset controller. */
	xhci->dma_quiesced=true;
	if(unlikely(!dev||!base||length<0x420||!name||!name[0]))RET(EINVAL);
	xhci->dev=dev;
	xhci->pdev=pdev;
	xhci->hcd.data=xhci;
	mutex_init(&xhci->command_lock,name);
	mutex_init(&xhci->submission_lock,name);
	mutex_init(&xhci->event_lock,name);
	xhci->base=base;
	xhci->length=length;
	dev_verbose(dev,"xHCI init: base=%p length=0x%zx",base,length);
	capreg=mmio_read32(base);
	caplength=capreg&0xffU;
	xhci->version=(uint16_t)(capreg>>16);
	dev_verbose(dev,"xHCI init: caplength=0x%x version=0x%x",caplength,xhci->version);
	if(caplength<0x20||caplength>length-0x400||xhci->version<0x90){
		log_debug("%s: invalid xHCI capability header at %p length=0x%zx: caplength=0x%x version=0x%x",dev->id,base,length,caplength,xhci->version);
		RET(ENODEV);
	}
	hcs1=mmio_read32((uint8_t*)base+4);
	xhci->hcc_params=mmio_read32((uint8_t*)base+0x10);
	dev_verbose(dev,"xHCI init: hcs1=0x%x hcc=0x%x",hcs1,xhci->hcc_params);
	xhci->force_32bit_dma=xhci_force_32bit_dma(pdev);
	r = xhci_configure_dma_mask(xhci);
	if (r)
		return r;
	xhci->max_slots=hcs1&0xffU;
	xhci->max_ports=(hcs1>>24)&0xffU;
	xhci->context_size=(xhci->hcc_params&BIT(2))?64:32;
	xhci->page_size=PAGE_SIZE;
	xhci->max_endpoint_interval=xhci_endpoint_interval_limit(pdev);
	xhci->trb_overfetch=xhci_trb_overfetch(pdev);
	dboff=mmio_read32((uint8_t*)base+0x14)&~3U;
	rtsoff=mmio_read32((uint8_t*)base+0x18)&~0x1fU;
	doorbell_bytes=(xhci->max_slots+1U)*4U;
	if(
		!xhci->max_slots||!xhci->max_ports||doorbell_bytes>length||dboff>length-doorbell_bytes||rtsoff>length-0x40||
		caplength+0x400U+xhci->max_ports*0x10U>length
	)RET(ERANGE);
	xhci->op=(uint8_t*)base+caplength;
	xhci->runtime=(uint8_t*)base+rtsoff;
	xhci->doorbells=(uint8_t*)base+dboff;
	xhci->port_protocols=zalloc(sizeof(*xhci->port_protocols)*xhci->max_ports);
	if(!xhci->port_protocols)RET(ENOMEM);
	if((r=xhci_parse_protocols(xhci))!=0){
		free(xhci->port_protocols);
		xhci->port_protocols=NULL;
		return r;
	}
	dev_verbose(dev,"xHCI init: protocols parsed");
	xhci->hcd.ops=&xhci_ops;
	xhci->hcd.dev=dev;
	strlcpy(xhci->hcd.bus.name,name,sizeof(xhci->hcd.bus.name));
	xhci->hcd.bus.busnum=-1;
	if(pdev){
		irq_flags=PCI_IRQ_MSIX|PCI_IRQ_MSI|PCI_IRQ_LEGACY;
		if(pdev->vendor==0x1b73&&(pdev->device==0x1000||pdev->device==0x1400))
			irq_flags=PCI_IRQ_LEGACY;
		r=usb_hcd_irq_register_pci(&xhci->irq,&xhci->hcd,pdev,irq_flags,xhci_irq_handler,xhci,name);
	}else r=usb_hcd_irq_register_of(&xhci->irq,&xhci->hcd,dev,0,xhci_irq_handler,xhci,name);
	if (r) {
		xhci_trace_failure(xhci, "irq-register", r);
		return r;
	}
	if((r=usb_register_hcd(&xhci->hcd))!=0){
		xhci_trace_failure(xhci, "hcd-register", r);
		usb_hcd_irq_release(&xhci->irq);
		return r;
	}
	dev_verbose(dev,"xHCI init: HCD registered");
	xhci_enable_interrupts(xhci);
	return 0;
}

int xhci_controller_destroy(xhci_controller*xhci){
	xhci_quiesce_result result;
	int quiesce_error;
	int r;
	if(!xhci)return EINVAL;
	/* HCD teardown stops pollers, cancels URBs and drains submitters before
	 * xhci_stop() releases the shared command and event rings. */
	if(xhci->hcd.bus.registered&&
		(r=usb_unregister_hcd(&xhci->hcd))!=0)return r;
	if(__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->dead,__ATOMIC_ACQUIRE)){
		quiesce_error=0;
		if(!xhci->op||!xhci->runtime)
			result=XHCI_UNREACHABLE;
		else{
			/* A transient inaccessible read may have cleared bus mastering;
			 * retry the complete bounded sequence before retaining ownership. */
			result=xhci_halt_reset(xhci,&quiesce_error);
		}
		xhci_record_quiesce_result(xhci,result,true);
	}
	if(!__atomic_load_n(&xhci->dma_quiesced,__ATOMIC_ACQUIRE)&&xhci->op)
		xhci_stop(&xhci->hcd);
	if(__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&xhci->dead,__ATOMIC_ACQUIRE)||
		!__atomic_load_n(&xhci->dma_quiesced,__ATOMIC_ACQUIRE)){
		if(!__atomic_load_n(&xhci->dma_retained,__ATOMIC_ACQUIRE))
			xhci_mark_retained(xhci,true);
		return EIO;
	}
	if(xhci->hcd.bus.registered&&
		(r=usb_unregister_hcd(&xhci->hcd))!=0)return r;
	usb_hcd_irq_release(&xhci->irq);
	if(xhci->platform_resources){
		r = usb_hcd_resources_release_checked(&xhci->resources);
		if (r)
			return r;
		xhci->platform_resources=false;
	}
	if(xhci->pci_enabled&&xhci->pdev){
		pci_clear_master(xhci->pdev);
		pci_disable_device(xhci->pdev);
		xhci->pci_enabled=false;
	}
	xhci_free_quarantined_devices(xhci);
	xhci_release_controller_memory(xhci,
		xhci_release_controller_memory_real,NULL);
	free(xhci->port_protocols);
	xhci->port_protocols=NULL;
	return 0;
}
