/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm MSM UART DM serial driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/soc/clock.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<platform.h>
#include"msm-uartdm.h"

#define UART_CR         0x0010
#define UART_CR_DM      0x00A8
#define UART_TF         0x000C
#define UART_TF_DM      0x0070
#define UART_SR         0x0008
#define UART_SR_DM      0x00A4
#define UART_ISR        0x0014
#define UART_ISR_DM     0x00B4
#define UART_RF         0x000C
#define UART_RF_DM      0x0070
#define UART_NCF_TX     0x0040
#define UART_NCF_TX_DM  0x0040

#define UART_SR_HUNT_CHAR                0x0080
#define UART_SR_RX_BREAK                 0x0040
#define UART_SR_PAR_FRAME_ERR            0x0020
#define UART_SR_OVERRUN                  0x0010
#define UART_SR_TX_EMPTY                 0x0008
#define UART_SR_TX_READY                 0x0004
#define UART_SR_RX_FULL                  0x0002
#define UART_SR_RX_READY                 0x0001
#define UART_ISR_TX_READY                0x0080
#define UART_CR_CMD_RESET_RX             0x0010
#define UART_CR_CMD_RESET_TX             0x0020
#define UART_CR_CMD_RESET_ERR            0x0030
#define UART_CR_CMD_RESET_BREAK_INT      0x0040
#define UART_CR_CMD_START_BREAK          0x0050
#define UART_CR_CMD_STOP_BREAK           0x0060
#define UART_CR_CMD_RESET_CTS            0x0070
#define UART_CR_CMD_RESET_STALE_INT      0x0080
#define UART_CR_CMD_PACKET_MODE          0x0090
#define UART_CR_CMD_MODE_RESET           0x00C0
#define UART_CR_CMD_SET_RFR              0x00D0
#define UART_CR_CMD_RESET_RFR            0x00E0
#define UART_CR_CMD_PROTECTION_EN        0x0100
#define UART_CR_CMD_STALE_EVENT_DISABLE  0x0600
#define UART_CR_CMD_STALE_EVENT_ENABLE   0x0500
#define UART_CR_CMD_FORCE_STALE          0x0400
#define UART_CR_CMD_RESET_TX_READY       0x0300
#define UART_CR_TX_DISABLE               0x0008
#define UART_CR_TX_ENABLE                0x0004
#define UART_CR_RX_DISABLE               0x0002
#define UART_CR_RX_ENABLE                0x0001
#define UART_TX_TIMEOUT_MS               10U
#define UART_TX_POLL_LIMIT               1000000U

#define ADR_REG(port,name) (port->io.ptr+(port->uartdm?name##_DM:name))

static const char*uart_msm_uart="Qualcomm MSM UART";

static const uartdm_layout uartdm_layout_v1={
	.name="Qualcomm MSM UART DM",
	.tx_fifo=UART_TF_DM,.rx_fifo=UART_RF_DM,
	.status=UART_SR_DM,.interrupt=UART_ISR_DM,.tx_count=UART_NCF_TX_DM,
};

static const uartdm_layout uartdm_layout_v14={
	.name="Qualcomm MSM UART DM v1.4",
	.tx_fifo=UART_TF_DM,.rx_fifo=UART_RF_DM,
	.status=UART_SR_DM,.interrupt=UART_ISR_DM,.tx_count=UART_NCF_TX_DM,
};
struct uartdm_port{
	union{
		uintn_t base;
		void*ptr;
	}io;
	clk*core;
	clk*iface;
	bool uartdm;
	const uartdm_layout*layout;
	bool resources_on;
	bool tx_started;
	bool broken;
};

static int uartdm_tx_wait(device*dev,bool nonblock){
	struct uartdm_port*port;
	uint64_t frequency,start,timeout;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE)||!port->io.ptr)RET(ENODEV);
	if(__atomic_load_n(&port->broken,__ATOMIC_ACQUIRE))RET(EIO);
	if(!port->tx_started){
		mmio_write32(ADR_REG(port,UART_CR),UART_CR_TX_ENABLE);
		port->tx_started=true;
	}
	frequency=timer_is_initialized()?timer_read_freq():0;
	start=frequency?timer_read_tick():0;
	timeout=MAX(1U,frequency/1000U*UART_TX_TIMEOUT_MS);
	for(unsigned poll=0;poll<UART_TX_POLL_LIMIT;poll++){
		uint32_t status=mmio_read32(port->uartdm?
			port->io.ptr+port->layout->status:ADR_REG(port,UART_SR));
		if((status&UART_SR_TX_READY)&&(!port->uartdm||
		   (status&UART_SR_TX_EMPTY)||
		   (mmio_read32(port->io.ptr+port->layout->interrupt)&UART_ISR_TX_READY))){
			if(port->uartdm)
				mmio_write32(ADR_REG(port,UART_CR),UART_CR_CMD_RESET_TX_READY);
			RET(0);
		}
		if(nonblock)RET(EAGAIN);
		if(frequency&&timer_read_tick()-start>=timeout)break;
		cpu_relax();
	}
	__atomic_store_n(&port->broken,true,__ATOMIC_RELEASE);
	RET(ETIMEDOUT);
}

static int uartdm_rx_wait(device*dev,bool nonblock){
	struct uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(!__atomic_load_n(&port->resources_on,__ATOMIC_ACQUIRE)||!port->io.ptr)RET(ENODEV);
	while(!(mmio_read32(port->uartdm?
	   port->io.ptr+port->layout->status:ADR_REG(port,UART_SR))&UART_SR_RX_READY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int uartdm_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->io.ptr))ERET(EINVAL);
	if(unlikely((r=uartdm_tx_wait(dev,nonblock))!=0))return -r;
	if(port->uartdm){
		mmio_write32(port->io.ptr+port->layout->tx_count,1);
		(void)mmio_read32(port->io.ptr+port->layout->tx_count);
		mmio_write32(port->io.ptr+port->layout->tx_fifo,c);
	}else mmio_write32(ADR_REG(port,UART_TF),c);
	errno=0;
	return 1;
}

static int uartdm_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	struct uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))ERET(EINVAL);
	if(unlikely((r=uartdm_rx_wait(dev,nonblock))!=0))return -r;
	(void)port;
	(void)c;
	ERET(ENOTSUP);
}

static int uartdm_release_resources(device*dev){
	struct uartdm_port*port=dev->data;
	int error;
	spinlock_lock(&dev->tx_lock);
	__atomic_store_n(&port->resources_on,false,__ATOMIC_RELEASE);
	spinlock_unlock(&dev->tx_lock);
	if(port->iface){
		if((error=clk_disable_unprepare_checked(port->iface)))return error;
		clk_put(port->iface);
		port->iface=NULL;
	}
	if(port->core){
		if((error=clk_disable_unprepare_checked(port->core)))return error;
		clk_put(port->core);
		port->core=NULL;
	}
	return 0;
}

static int uartdm_probe(device*dev){
	struct uartdm_port*port;
	int error,cleanup;
	const char*name;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<0x100))RET(ERANGE);
	port->io.base=dev->res->base;
	if(dev->of.match->data==&uart_msm_uart)
		name=uart_msm_uart;
	else if(dev->of.match->data){
		port->uartdm=true;
		port->layout=dev->of.match->data;
		name=port->layout->name;
	}else
		RET(EINVAL);
	if(!(port->core=clk_get(dev,"core")))return errno?:ENODEV;
	if(port->uartdm&&!(port->iface=clk_get(dev,"iface"))){
		error=errno?:ENODEV;
		goto fail;
	}
	if((error=clk_prepare_enable(port->core)))goto fail;
	if(port->iface){
		if((error=clk_prepare_enable(port->iface)))goto fail;
	}
	if((error=pinctrl_apply_default(dev)))goto fail;
	port->tx_started=false;
	__atomic_store_n(&port->broken,false,__ATOMIC_RELEASE);
	__atomic_store_n(&port->resources_on,true,__ATOMIC_RELEASE);
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN")",
		name,
		dev->res->real,port->io.base
	);
	return 0;
	fail:
	if((cleanup=uartdm_release_resources(dev))){
		dev->remove_pending=true;
		return cleanup;
	}
	return error;
}

static of_match msm_uartdm_of_match[]={
	{"qcom,msm-uartdm-v1.4",&uartdm_layout_v14},
	{"qcom,msm-uartdm-v1.3",&uartdm_layout_v1},
	{"qcom,msm-uartdm-v1.2",&uartdm_layout_v1},
	{"qcom,msm-uartdm-v1.1",&uartdm_layout_v1},
	{"qcom,msm-uartdm",&uartdm_layout_v1},
	{"qcom,msm-uart",&uart_msm_uart},
	{NULL,NULL},
};

static serial_driver msm_uartdm={
	.driver = {
		.id        = "msm-uartdm",
		.name      = "Qualcomm MSM UART DM serial driver",
		.type      = DRIVER_SERIAL,
		.probe     = uartdm_probe,
		.remove    = uartdm_release_resources,
		.data_size = sizeof(struct uartdm_port),
		.of        = msm_uartdm_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.putc = uartdm_putc,
	.getc = uartdm_getc,
	.tx_wait = uartdm_tx_wait,
	.rx_wait = uartdm_rx_wait,
};

REGISTER_DRIVER(msm_uartdm);
