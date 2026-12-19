/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-uartdm-private.h"
#include<errno.h>
#include<platform.h>
#include"uart-control.h"

#define UARTDM_CONTROL_WRITE (SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_FLOW)
#define UARTDM_CONTROL_READ (UARTDM_CONTROL_WRITE|SERIAL_CONTROL_INPUT_EMPTY|\
	SERIAL_CONTROL_OUTPUT_EMPTY)

typedef struct uartdm_baud_map{
	uint16_t divisor;
	uint8_t code;
	uint8_t rxstale;
}uartdm_baud_map;

static const uartdm_baud_map uartdm_baud_table[]={
	{    1,0xff,31 },{    2,0xee,16 },{    3,0xdd, 8 },{    4,0xcc, 6 },
	{    6,0xbb, 6 },{    8,0xaa, 6 },{   12,0x99, 6 },{   16,0x88, 1 },
	{   24,0x77, 1 },{   32,0x66, 1 },{   48,0x55, 1 },{   96,0x44, 1 },
	{  192,0x33, 1 },{  384,0x22, 1 },{  768,0x11, 1 },{ 1536,0x00, 1 },
};

static uintn_t uartdm_control_begin(uartdm_port*port){
	uintn_t flags=irq_save();
	spinlock_lock(&port->control_lock);
	return flags;
}

static void uartdm_control_end(uartdm_port*port,uintn_t flags){
	spinlock_unlock(&port->control_lock);
	irq_restore(flags);
}

static void uartdm_hw_reset(uartdm_port*port){
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_RX);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_TX);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_ERR);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_BREAK_INT);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_CTS);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_RFR);
	uint32_t mr1=uartdm_read(port,UARTDM_MR1);
	mr1&=~UARTDM_MR1_RX_RDY_CTL;
	uartdm_write(port,UARTDM_MR1,mr1);
	uartdm_write(port,UARTDM_DMEN,0);
}

static void uartdm_rearm_receive(uartdm_port*port){
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_STALE_INT);
	uartdm_write(port,UARTDM_DMRX,UARTDM_DMRX_FULL);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_STALE_EVENT_ENABLE);
}

static const uartdm_baud_map*uartdm_find_baud(
	uartdm_port*port,unsigned baud,uint64_t*rate
){
	uint64_t target=port->core_rate;
	uint64_t best_diff=UINT64_MAX;
	const uartdm_baud_map*best=&uartdm_baud_table[0];
	uint64_t divisor,result,diff;
	if(port->core_clock){
		int64_t rounded=clk_round_rate(port->core_clock,16ULL*baud);
		if(rounded>0)target=(uint64_t)rounded;
	}
	if(!target||target/16U<baud)return NULL;
	divisor=uart_control_divide_round(target,16ULL*baud);
	if(!divisor)return NULL;
	for(unsigned i=0;i<sizeof(uartdm_baud_table)/sizeof(*uartdm_baud_table);i++){
		const uartdm_baud_map*entry=&uartdm_baud_table[i];
		if(entry->divisor>divisor)continue;
		result=target/entry->divisor/16U;
		diff=result>baud?result-baud:baud-result;
		if(diff<best_diff){
			best_diff=diff;
			best=entry;
			if(!diff)break;
		}
	}
	if(best_diff==UINT64_MAX)return NULL;
	*rate=target;
	return best;
}

int uartdm_set_baud(uartdm_port*port,unsigned baud){
	const uartdm_baud_map*entry;
	uint64_t rate;
	uint32_t rxstale,watermark;
	uintn_t flags;
	int r=0;
	if(!port||!port->io.ptr)return EINVAL;
	if(port->console_owned||port->early_configured)return ENOTSUP;
	if(baud<300||baud>4000000)return ERANGE;
	flags=uartdm_control_begin(port);
	if(!(entry=uartdm_find_baud(port,baud,&rate))){
		r=ERANGE;
		goto out;
	}
	if(port->core_clock&&rate!=port->core_rate){
		if((r=clk_set_rate(port->core_clock,rate))!=0)goto out;
	}
	port->core_rate=rate;
	port->baud_rate=rate/entry->divisor/16U;
	uartdm_write(port,UARTDM_CSR,entry->code);
	rxstale=entry->rxstale;
	watermark=UARTDM_IPR_STALE_LSB&rxstale;
	watermark|=UARTDM_DM_IPR_STALE_TIMEOUT_MSB&(rxstale<<2);
	uartdm_write(port,UARTDM_IPR,watermark);
	uartdm_write(port,UARTDM_RFWR,(port->rx_fifo_depth*3U)/4U);
	uartdm_write(port,UARTDM_TFWR,10);
	spinlock_lock(&port->tx_lock);
	bool pending=uartdm_tx_drain_locked(port);
	spinlock_unlock(&port->tx_lock);
	if(pending){
		r=EBUSY;
		goto out;
	}
	for(unsigned i=0;i<UARTDM_WAIT_LOOPS;i++){
		if(uartdm_read(port,UARTDM_SR)&UARTDM_SR_TX_EMPTY)break;
		cpu_relax();
	}
	if(!(uartdm_read(port,UARTDM_SR)&UARTDM_SR_TX_EMPTY)){
		r=EBUSY;
		goto out;
	}
	uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_PROTECTION_EN);
	uartdm_hw_reset(port);
	uartdm_write(port,UARTDM_CR,UARTDM_CR_TX_ENABLE|UARTDM_CR_RX_ENABLE);
	port->imr=UARTDM_IMR_RX_ALL;
	uartdm_write(port,UARTDM_IMR,port->imr);
	uartdm_rearm_receive(port);
	out:
	uartdm_control_end(port,flags);
	return r;
}

static uint32_t uartdm_mr2_encode(const serial_configuration*config){
	uint32_t mr2=0;
	switch(config->data_bits?config->data_bits:8){
		case 5:mr2|=UARTDM_MR2_BITS_PER_CHAR_5;break;
		case 6:mr2|=UARTDM_MR2_BITS_PER_CHAR_6;break;
		case 7:mr2|=UARTDM_MR2_BITS_PER_CHAR_7;break;
		case 8:mr2|=UARTDM_MR2_BITS_PER_CHAR_8;break;
		default:return UINT32_MAX;
	}
	switch(config->parity){
		case SERIAL_PARITY_DEFAULT:
		case SERIAL_PARITY_NONE:mr2|=UARTDM_MR2_PARITY_NONE;break;
		case SERIAL_PARITY_ODD:mr2|=UARTDM_MR2_PARITY_ODD;break;
		case SERIAL_PARITY_EVEN:mr2|=UARTDM_MR2_PARITY_EVEN;break;
		case SERIAL_PARITY_SPACE:mr2|=UARTDM_MR2_PARITY_SPACE;break;
		case SERIAL_PARITY_MARK:return UINT32_MAX;
	}
	switch(config->stop_bits){
		case SERIAL_STOP_DEFAULT:
		case SERIAL_STOP_ONE:mr2|=UARTDM_MR2_STOP_BIT_LEN_ONE;break;
		case SERIAL_STOP_TWO:mr2|=UARTDM_MR2_STOP_BIT_LEN_TWO;break;
		case SERIAL_STOP_ONE_HALF:return UINT32_MAX;
	}
	return mr2;
}

static int uartdm_apply_line(uartdm_port*port,uint32_t mr2){
	uintn_t flags=uartdm_control_begin(port);
	uint32_t value=uartdm_read(port,UARTDM_MR2);
	value&=~(UARTDM_MR2_BITS_PER_CHAR|UARTDM_MR2_STOP_BIT_LEN_TWO|
		UARTDM_MR2_PARITY_MODE);
	value|=mr2;
	uartdm_write(port,UARTDM_MR2,value);
	int r=uartdm_read(port,UARTDM_MR2)==value?0:EIO;
	uartdm_control_end(port,flags);
	return r;
}

int uartdm_get_configuration(device*dev,serial_configuration*configuration){
	uartdm_port*port=dev?dev->data:NULL;
	uint32_t mr2;
	if(!port||!configuration)return EINVAL;
	if(!port->started)return ENODEV;
	if(port->console_owned||port->early_configured)return ENOTSUP;
	mr2=uartdm_read(port,UARTDM_MR2);
	serial_parity parity=SERIAL_PARITY_NONE;
	serial_stop_bits stop=SERIAL_STOP_ONE;
	switch(mr2&UARTDM_MR2_PARITY_MODE){
		case UARTDM_MR2_PARITY_ODD:parity=SERIAL_PARITY_ODD;break;
		case UARTDM_MR2_PARITY_EVEN:parity=SERIAL_PARITY_EVEN;break;
		case UARTDM_MR2_PARITY_SPACE:parity=SERIAL_PARITY_SPACE;break;
		default:break;
	}
	switch(mr2&(UARTDM_MR2_STOP_BIT_LEN_ONE|UARTDM_MR2_STOP_BIT_LEN_TWO)){
		case UARTDM_MR2_STOP_BIT_LEN_TWO:stop=SERIAL_STOP_TWO;break;
		default:break;
	}
	*configuration=(serial_configuration){
		.baud_rate=port->baud_rate,
		.data_bits=((mr2&UARTDM_MR2_BITS_PER_CHAR)>>4)+5U,
		.parity=parity,
		.stop_bits=stop,
		.receive_fifo_depth=port->rx_fifo_depth,
		.control_mask=UARTDM_CONTROL_READ,
	};
	return 0;
}

int uartdm_set_configuration(
	device*dev,const serial_configuration*requested,serial_configuration*actual
){
	uartdm_port*port=dev?dev->data:NULL;
	uint32_t mr2;
	unsigned baud;
	int r;
	if(!port||!requested||!actual)return EINVAL;
	if(!port->started)return ENODEV;
	if(port->console_owned||port->early_configured)return ENOTSUP;
	mr2=uartdm_mr2_encode(requested);
	if(mr2==UINT32_MAX)return ENOTSUP;
	baud=requested->baud_rate?requested->baud_rate:port->baud_rate;
	if(baud<300||baud>4000000)return ERANGE;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	uartdm_dma_rx_stop(port,false);
	if((r=uartdm_set_baud(port,baud))==0)r=uartdm_apply_line(port,mr2);
	if(!r)r=uartdm_dma_rx_start(port)?0:r;
	mutex_unlock(&port->configuration_lock);
	if(r)return r;
	return uartdm_get_configuration(dev,actual);
}

int uartdm_get_control(device*dev,uint32_t*control){
	uartdm_port*port=dev?dev->data:NULL;
	uint32_t value=0,mr1,flags;
	if(!port||!control)return EINVAL;
	if(!port->started)return ENODEV;
	if(port->console_owned||port->early_configured)return ENOTSUP;
	flags=uartdm_control_begin(port);
	mr1=uartdm_read(port,UARTDM_MR1);
	if(mr1&UARTDM_MR1_RX_RDY_CTL)value|=SERIAL_CONTROL_RTS;
	if(mr1&UARTDM_MR1_CTS_CTL)value|=SERIAL_CONTROL_HARDWARE_FLOW;
	if(serial_ring_empty(&port->rx)&&!(uartdm_read(port,UARTDM_SR)&
		(UARTDM_SR_RX_READY|UARTDM_SR_RX_FULL)))value|=SERIAL_CONTROL_INPUT_EMPTY;
	if(serial_ring_empty(&port->tx)&&(uartdm_read(port,UARTDM_SR)&
		UARTDM_SR_TX_EMPTY))value|=SERIAL_CONTROL_OUTPUT_EMPTY;
	uartdm_control_end(port,flags);
	*control=value;
	return 0;
}

int uartdm_set_control(device*dev,uint32_t control){
	uartdm_port*port=dev?dev->data:NULL;
	uint32_t mr1;
	int r;
	if(!port||(control&~UARTDM_CONTROL_WRITE))return EINVAL;
	if(!port->started)return ENODEV;
	if(port->console_owned||port->early_configured)return ENOTSUP;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	uintn_t flags=uartdm_control_begin(port);
	mr1=uartdm_read(port,UARTDM_MR1);
	mr1&=~(UARTDM_MR1_RX_RDY_CTL|UARTDM_MR1_CTS_CTL);
	if(control&SERIAL_CONTROL_RTS)mr1|=UARTDM_MR1_RX_RDY_CTL;
	if(control&SERIAL_CONTROL_HARDWARE_FLOW)mr1|=UARTDM_MR1_CTS_CTL;
	uartdm_write(port,UARTDM_MR1,mr1);
	r=uartdm_read(port,UARTDM_MR1)==mr1?0:EIO;
	if(!r&&!(mr1&(UARTDM_MR1_RX_RDY_CTL|UARTDM_MR1_CTS_CTL)))
		uartdm_write(port,UARTDM_CR,UARTDM_CR_CMD_RESET_RFR);
	uartdm_control_end(port,flags);
	mutex_unlock(&port->configuration_lock);
	return r;
}
