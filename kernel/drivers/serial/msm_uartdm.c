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
#include<kernel/tty/serial.h>
#include<platform.h>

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

#define ADR_REG(port,name) (port->io.ptr+(port->uartdm?name##_DM:name))

static const char*uart_msm_uart="Qualcomm MSM UART";
static const char*uart_msm_uartdm="Qualcomm MSM UART DM";

struct uartdm_port{
	union{
		uintn_t base;
		void*ptr;
	}io;
	bool uartdm;
	bool skip_init;
	bool mem32;
};

static int uartdm_tx_wait(device*dev,bool nonblock){
	struct uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->io.ptr))RET(EINVAL);
	while(!(mmio_read32(ADR_REG(port,UART_SR))&UART_SR_TX_READY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	while(!(mmio_read32(ADR_REG(port,UART_ISR))&UART_ISR_TX_READY)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	mmio_write32(ADR_REG(port,UART_CR),UART_CR_CMD_RESET_TX_READY);
	RET(0);
}

static int uartdm_rx_wait(device*dev,bool nonblock){
	struct uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)||!port->io.ptr))RET(EINVAL);
	while(!(mmio_read32(ADR_REG(port,UART_SR))&UART_SR_RX_READY)){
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
	if(port->uartdm)mmio_write32(port->io.ptr+UART_NCF_TX_DM,1);
	mmio_write32(ADR_REG(port,UART_TF),c);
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

static int uartdm_probe(device*dev){
	struct uartdm_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<0x100))RET(ERANGE);
	port->io.base=dev->res->base;
	if(dev->of.match->data==&uart_msm_uartdm)
		port->uartdm=true;
	else if(dev->of.match->data!=&uart_msm_uart)
		RET(EINVAL);
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN")",
		*(const char**)dev->of.match->data,
		dev->res->real,port->io.base
	);
	return 0;
}

static of_match msm_uartdm_of_match[]={
	{"qcom,msm-uartdm-v1.4",&uart_msm_uartdm},
	{"qcom,msm-uartdm-v1.3",&uart_msm_uartdm},
	{"qcom,msm-uartdm-v1.2",&uart_msm_uartdm},
	{"qcom,msm-uartdm-v1.1",&uart_msm_uartdm},
	{"qcom,msm-uartdm",&uart_msm_uartdm},
	{"qcom,msm-uart",&uart_msm_uart},
	{NULL,NULL},
};

static serial_driver msm_uartdm={
	.driver = {
		.id        = "msm-uartdm",
		.name      = "Qualcomm MSM UART DM serial driver",
		.type      = DRIVER_SERIAL,
		.probe     = uartdm_probe,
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
