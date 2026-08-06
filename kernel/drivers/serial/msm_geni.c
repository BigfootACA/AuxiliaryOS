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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/kernel.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/driver/serial.h>
#include<platform.h>
#define GENI_FORCE_DEFAULT_REG          0x20
#define SE_GENI_M_CMD0                  0x600
#define SE_GENI_M_CMD_CTRL_REG          0x604
#define SE_GENI_M_IRQ_STATUS            0x610
#define SE_GENI_M_IRQ_CLEAR             0x618
#define SE_GENI_S_CMD_CTRL_REG          0x634
#define SE_GENI_S_IRQ_STATUS            0x640
#define SE_GENI_S_IRQ_CLEAR             0x648
#define SE_GENI_TX_FIFOn                0x700
#define SE_GENI_RX_FIFOn                0x780
#define SE_GENI_RX_FIFO_STATUS          0x804
#define SE_GENI_TX_WATERMARK_REG        0x80c
#define FORCE_DEFAULT                   BIT(0)
#define SE_UART_TX_TRANS_LEN            0x270
#define M_OPCODE_SHFT                   27
#define M_CMD_DONE_EN                   BIT(0)
#define M_CMD_ABORT_EN                  BIT(5)
#define M_GENI_CMD_ABORT                BIT(1)
#define S_GENI_CMD_ABORT                BIT(1)
#define S_CMD_DONE_EN                   BIT(0)
#define S_CMD_ABORT_EN                  BIT(5)
#define RX_LAST                         BIT(31)
#define RX_LAST_BYTE_VALID_MSK          0x70000000
#define RX_LAST_BYTE_VALID_SHFT         28
#define RX_FIFO_WC_MSK                  0x1ffffff
#define UART_START_TX                   0x1
#define DEF_TX_WM                       2
#define M_TX_FIFO_WATERMARK_EN          BIT(30)

static const char*uart_msm_geni_uart="Qualcomm QUP GENI UART";
static const char*uart_msm_geni_debug="Qualcomm QUP GENI Debug UART";
static const char*uart_msm_geni_console="Qualcomm QUP GENI Console";

struct geni_port{
	union{
		uintn_t base;
		void*ptr;
	}io;
        uint32_t poll_cached_bytes;
        uint32_t poll_cached_bytes_cnt;
	bool debug;
	bool console;
	bool skip_init;
	bool mem32;
};

static bool qcom_geni_serial_poll_bit(
	struct geni_port*port,
	int offset,
	int field,
	bool set
){
        u32 reg;
        unsigned long timeout=20000;
        while(timeout>0){
                reg=mmio_read32(port->io.ptr+offset);
                if((bool)(reg&field)==set)return true;
                cpu_relax();
                timeout-=1;
        }
        return false;
}
static void qcom_geni_serial_setup_tx(struct geni_port*port,uint32_t size){
        mmio_write32(port->io.ptr+SE_UART_TX_TRANS_LEN,size);
        mmio_write32(port->io.ptr+SE_GENI_M_CMD0,UART_START_TX<<M_OPCODE_SHFT);
}
static void qcom_geni_serial_poll_tx_done(struct geni_port*port){
        uint32_t clear=M_CMD_DONE_EN;
        if(!qcom_geni_serial_poll_bit(port,SE_GENI_M_IRQ_STATUS,M_CMD_DONE_EN,true)){
                mmio_write32(port->io.ptr+SE_GENI_M_CMD_CTRL_REG,M_GENI_CMD_ABORT);
                qcom_geni_serial_poll_bit(port,SE_GENI_M_IRQ_STATUS,M_CMD_ABORT_EN,true);
                clear|=M_CMD_ABORT_EN;
        }
        mmio_write32(port->io.ptr+SE_GENI_M_IRQ_CLEAR,clear);
}
//
//static void qcom_geni_serial_abort_rx(struct geni_port *port){
//        mmio_write32(port->io.ptr+SE_GENI_S_CMD_CTRL_REG,S_GENI_CMD_ABORT);
//        qcom_geni_serial_poll_bit(port,SE_GENI_S_CMD_CTRL_REG,S_GENI_CMD_ABORT,false);
//        mmio_write32(port->io.ptr+SE_GENI_S_IRQ_CLEAR,S_CMD_DONE_EN|S_CMD_ABORT_EN);
//        mmio_write32(port->io.ptr+GENI_FORCE_DEFAULT_REG,FORCE_DEFAULT);
//}

//static int geni_rx_wait(device*dev,bool nonblock){
//	uint32_t v;
//	struct geni_port*port;
//	if(unlikely(!dev))RET(EINVAL);
//	if(unlikely(!(port=dev->data)))RET(EINVAL);
//	if(unlikely(!port->io.ptr))RET(EINVAL);
//	while(true){
//		v=mmio_read32_mask(GENI4_DATA,GENI_S_IRQ_STATUS);
//		if(v&(RX_LAST_IRQ|RX_FIFO_WATERMARK_IRQ))break;
//		if(nonblock)ERET(EAGAIN);
//		cpu_relax();
//	}
//	ERET(0);
//}

static int pl01x_putc(device*dev,bool nonblock,uint8_t c){
	struct geni_port*port;
	(void)nonblock;
	if(unlikely(!dev||!(port=dev->data)||!port->io.ptr))ERET(EINVAL);
        mmio_write32(port->io.ptr+SE_GENI_TX_WATERMARK_REG,DEF_TX_WM);
        qcom_geni_serial_setup_tx(port,1);
        WARN_ON(!qcom_geni_serial_poll_bit(port,SE_GENI_M_IRQ_STATUS,M_TX_FIFO_WATERMARK_EN,true));
        mmio_write32(port->io.ptr+SE_GENI_TX_FIFOn,c);
        mmio_write32(port->io.ptr+SE_GENI_M_IRQ_CLEAR,M_TX_FIFO_WATERMARK_EN);
        qcom_geni_serial_poll_tx_done(port);
	errno=0;
	return 1;
}

static int pl01x_getc(device*dev,bool nonblock,uint8_t*c){
        int word_cnt;
        uint64_t status;
	struct geni_port*port;
	(void)nonblock;
	if(unlikely(!c))ERET(EINVAL);
	*c=0;
	if(unlikely(!dev||!(port=dev->data)||!port->io.ptr))ERET(EINVAL);
        if(port->poll_cached_bytes_cnt<=0){
                status=mmio_read32(port->io.ptr+SE_GENI_M_IRQ_STATUS);
                mmio_write32(port->io.ptr+SE_GENI_M_IRQ_CLEAR,status);
                status=mmio_read32(port->io.ptr+SE_GENI_S_IRQ_STATUS);
                mmio_write32(port->io.ptr+SE_GENI_S_IRQ_CLEAR,status);
                status=mmio_read32(port->io.ptr+SE_GENI_RX_FIFO_STATUS);
                word_cnt=status&RX_FIFO_WC_MSK;
                if(!word_cnt)ERET(ENODATA);
                if(word_cnt==1&&(status&RX_LAST))
			port->poll_cached_bytes_cnt=
                                (status&RX_LAST_BYTE_VALID_MSK)
				>>RX_LAST_BYTE_VALID_SHFT;
                if(port->poll_cached_bytes_cnt==0)
                        port->poll_cached_bytes_cnt=4;
                port->poll_cached_bytes=mmio_read32(port->io.ptr+SE_GENI_RX_FIFOn);
        }
        port->poll_cached_bytes_cnt--;
        *c=port->poll_cached_bytes&0xff;
        port->poll_cached_bytes>>=8;
	errno=0;
	return 1;
}

static int geni_probe(device*dev){
	struct geni_port*port;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<0x100))RET(ERANGE);
	port->io.base=dev->res->base;
	if(dev->of.match->data==&uart_msm_geni_debug)
		port->console=true;
	else if(dev->of.match->data==&uart_msm_geni_console)
		port->debug=true;
	else if(dev->of.match->data!=&uart_msm_geni_uart)
		RET(EINVAL);
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN")",
		*(const char**)dev->of.match->data,
		dev->res->real,port->io.base
	);
	return 0;
}

static of_match msm_geni_of_match[]={
	{"qcom,msm-geni-console",&uart_msm_geni_console},
	{"qcom,geni-debug-uart",&uart_msm_geni_debug},
	{"qcom,geni-uart",&uart_msm_geni_uart},
	{NULL,NULL},
};

static serial_driver msm_geni={
	.driver = {
		.id        = "msm-geni",
		.name      = "Qualcomm QUP GENI serial driver",
		.type      = DRIVER_SERIAL,
		.probe     = geni_probe,
		.data_size = sizeof(struct geni_port),
		.of        = msm_geni_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	//.read = geni_read,
	//.write = geni_write,
	//.tx_wait = geni_tx_wait,
	//.rx_wait = geni_rx_wait,
	.putc = pl01x_putc,
	.getc = pl01x_getc,
};

REGISTER_DRIVER(msm_geni);
