/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rockchip SPI host controller.  The register model and FIFO handling follow
 * Linux drivers/spi/spi-rockchip.c, adapted to this kernel's synchronous core.
 */

#include"rockchip-spi.h"

uint32_t rk_spi_read(rk_spi*d,unsigned reg){
	return mmio_read32(d->base+reg);
}

void rk_spi_write(rk_spi*d,unsigned reg,uint32_t value){
	mmio_write32(d->base+reg,value);
}

void rk_spi_enable(rk_spi*d,bool enable){
	rk_spi_write(d,RK_SPI_SSIENR,enable?1U:0U);
}

uint32_t rk_spi_fifo_length(rk_spi*d){
	switch(d->version){
		case RK_SPI_VER2_TYPE1:
		case RK_SPI_VER2_TYPE2:return 64U;
		default:return 32U;
	}
}

static uint32_t rk_spi_get_tx_word(rk_spi*d){
	uint32_t value=0;
	if(d->tx){
		value=d->tx[0];
		if(d->bytes_per_word==2U)value|=(uint32_t)d->tx[1]<<8;
		d->tx+=d->bytes_per_word;
	}
	return value;
}

static void rk_spi_put_rx_word(rk_spi*d,uint32_t value){
	if(d->rx){
		d->rx[0]=(uint8_t)value;
		if(d->bytes_per_word==2U)d->rx[1]=(uint8_t)(value>>8);
		d->rx+=d->bytes_per_word;
	}
}

static void rk_spi_fill_fifo(rk_spi*d){
	unsigned used=rk_spi_read(d,RK_SPI_TXFLR);
	unsigned room=used<d->fifo_length?d->fifo_length-used:0;
	while(d->tx_left&&room--){
		rk_spi_write(d,RK_SPI_TXDR,rk_spi_get_tx_word(d));
		d->tx_left--;
	}
}

static void rk_spi_drain_fifo_poll(rk_spi*d){
	unsigned words=rk_spi_read(d,RK_SPI_RXFLR);
	words=(unsigned)MIN((size_t)words,d->rx_left);
	while(words--){
		rk_spi_put_rx_word(d,rk_spi_read(d,RK_SPI_RXDR));
		d->rx_left--;
	}
}

static void rk_spi_drain_fifo_irq(rk_spi*d){
	unsigned words=rk_spi_read(d,RK_SPI_RXFLR);
	size_t remaining;
	words=(unsigned)MIN((size_t)words,d->rx_left);
	remaining=d->rx_left-words;
	if(remaining){
		unsigned threshold=rk_spi_read(d,RK_SPI_RXFTLR)+1U;
		if(remaining<threshold){
			remaining=threshold;
			words=(unsigned)(d->rx_left-remaining);
		}
	}
	d->rx_left=remaining;
	while(words--)rk_spi_put_rx_word(d,rk_spi_read(d,RK_SPI_RXDR));
}

static void rk_spi_finish_locked(rk_spi*d,int status){
	rk_spi_enable(d,false);
	rk_spi_write(d,RK_SPI_IMR,0);
	rk_spi_write(d,RK_SPI_ICR,UINT32_MAX);
	d->transfer_status=status,d->active=false;
}

bool rk_spi_irq_handler(unsigned irq,void*arg){
	rk_spi*d=arg;
	uint32_t status,mask;
	uintn_t flags;
	bool wake=false,handled;
	(void)irq;
	if(unlikely(!d||!d->base))return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	mask=rk_spi_read(d,RK_SPI_IMR);
	status=rk_spi_read(d,RK_SPI_ISR)&mask;
	handled=status!=0;
	if(!handled){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return false;
	}
	if(!d->active){
		rk_spi_write(d,RK_SPI_IMR,0);
		rk_spi_write(d,RK_SPI_ICR,UINT32_MAX);
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return true;
	}
	if(status&RK_SPI_INT_ERRORS){
		rk_spi_finish_locked(d,EIO);
		wake=true;
	}else if(status&RK_SPI_INT_RF_FULL){
		if(d->tx_left)rk_spi_fill_fifo(d);
		rk_spi_drain_fifo_irq(d);
		if(!d->rx_left){
			rk_spi_finish_locked(d,0);
			wake=true;
		}
	}
	rk_spi_write(d,RK_SPI_ICR,UINT32_MAX);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(wake)complete(&d->complete);
	return true;
}

static bool rk_spi_can_irq(rk_spi*d){
	int r;
	if(
		!d->irq_claimed||!irq_is_ready()||!irq_enabled()||
		!sched_is_enabled()||!timer_is_initialized()
	)return false;
	if(!d->irq_armed){
		if((r=irq_set_type(d->irq,d->irq_type))!=0)return false;
		irq_enable(d->irq);
		d->irq_armed=true;
	}
	return true;
}

static uint32_t rk_spi_baud_divisor(rk_spi*d,uint32_t speed){
	uint64_t divisor;
	if(!speed)return RK_SPI_BAUD_MAX;
	divisor=2U*((uint64_t)d->input_hz/(2U*speed)+!!((uint64_t)d->input_hz%(2U*speed)));
	divisor=MIN(MAX(divisor,(uint64_t)RK_SPI_BAUD_MIN),(uint64_t)RK_SPI_BAUD_MAX);
	return (uint32_t)divisor;
}

static int rk_spi_configure(
	rk_spi*d,spi_device*spi,spi_transfer*transfer,uint8_t bits,
	uint32_t speed,size_t words
){
	uint32_t control=RK_SPI_CR0_BHT_8|RK_SPI_CR0_SSD_ONE|
		RK_SPI_CR0_EM_BIG|RK_SPI_CR0_RSD(d->sample_delay);
	unsigned threshold;
	if(bits==4U)control|=RK_SPI_CR0_DFS_4;
	else if(bits==8U)control|=RK_SPI_CR0_DFS_8;
	else if(bits==16U)control|=RK_SPI_CR0_DFS_16;
	else return ENOTSUP;
	if(spi->mode&SPI_CPHA)control|=RK_SPI_CR0_CPHA;
	if(spi->mode&SPI_CPOL)control|=RK_SPI_CR0_CPOL;
	if(spi->mode&SPI_LSB_FIRST)control|=RK_SPI_CR0_LSB;
	if((spi->mode&SPI_CS_HIGH)&&spi->chip_select<RK_SPI_NATIVE_CS)
		control|=RK_SPI_CR0_SOI(spi->chip_select);
	if(transfer->rx_buf&&!transfer->tx_buf)control|=RK_SPI_CR0_XFM_RO;
	else control|=RK_SPI_CR0_XFM_TR;
	rk_spi_enable(d,false);
	rk_spi_write(d,RK_SPI_IMR,0);
	rk_spi_write(d,RK_SPI_ICR,UINT32_MAX);
	rk_spi_write(d,RK_SPI_CTRLR0,control);
	rk_spi_write(d,RK_SPI_CTRLR1,(uint32_t)(words-1U));
	threshold=words<d->fifo_length?(unsigned)words:d->fifo_length/2U;
	rk_spi_write(d,RK_SPI_RXFTLR,threshold-1U);
	rk_spi_write(d,RK_SPI_TXFTLR,d->fifo_length/2U-1U);
	rk_spi_write(d,RK_SPI_DMATDLR,d->fifo_length/2U-1U);
	rk_spi_write(d,RK_SPI_DMARDLR,0);
	rk_spi_write(d,RK_SPI_DMACR,0);
	rk_spi_write(d,RK_SPI_BAUDR,rk_spi_baud_divisor(d,speed));
	return 0;
}

static uint64_t rk_spi_timeout_ms(size_t words,uint8_t bits,uint32_t speed){
	uint64_t milliseconds;
	if(!speed)return 1000U;
	milliseconds=((uint64_t)words*bits*1000U)/speed;
	if(((uint64_t)words*bits*1000U)%speed)milliseconds++;
	return MAX(milliseconds*4U+100U,1000U);
}

static int rk_spi_transfer_irq(
	rk_spi*d,spi_transfer*transfer,size_t words,uint8_t bits,uint32_t speed
){
	uintn_t flags;
	int r;
	completion_reinit(&d->complete);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->tx=transfer->tx_buf,d->rx=transfer->rx_buf;
	d->tx_left=transfer->tx_buf?words:0;
	d->rx_left=words,d->transfer_status=0,d->active=true;
	rk_spi_enable(d,true);
	if(d->tx_left)rk_spi_fill_fifo(d);
	rk_spi_write(d,RK_SPI_IMR,RK_SPI_INT_RF_FULL|RK_SPI_INT_ERRORS);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	do{
		r=wait_for_completion_timeout(&d->complete,rk_spi_timeout_ms(words,bits,speed));
	}while(r==EINTR);
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(r&&d->active)rk_spi_finish_locked(d,r);
	if(!r)r=d->transfer_status;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	return r;
}

static int rk_spi_transfer_poll(
	rk_spi*d,spi_transfer*transfer,size_t words,uint8_t bits,uint32_t speed
){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+rk_spi_timeout_ms(words,bits,speed):0;
	uint64_t spins=RK_SPI_POLL_SPINS+MIN((uint64_t)transfer->len*1024U,(uint64_t)UINT32_MAX);
	d->tx=transfer->tx_buf,d->rx=transfer->rx_buf;
	d->tx_left=transfer->tx_buf?words:0,d->rx_left=words;
	rk_spi_enable(d,true);
	while(d->rx_left){
		uint32_t raw=rk_spi_read(d,RK_SPI_RISR);
		if(raw&RK_SPI_INT_ERRORS){
			rk_spi_finish_locked(d,EIO);
			return EIO;
		}
		if(d->tx_left)rk_spi_fill_fifo(d);
		rk_spi_drain_fifo_poll(d);
		if(deadline){
			if(timer_read_milliseconds()>=deadline){
				rk_spi_finish_locked(d,ETIMEDOUT);
				return ETIMEDOUT;
			}
		}else if(!--spins){
			rk_spi_finish_locked(d,ETIMEDOUT);
			return ETIMEDOUT;
		}
		cpu_relax();
	}
	for(unsigned wait=1000000U;rk_spi_read(d,RK_SPI_SR)&RK_SPI_SR_BUSY;wait--){
		if(!wait){
			rk_spi_finish_locked(d,ETIMEDOUT);
			return ETIMEDOUT;
		}
		cpu_relax();
	}
	rk_spi_finish_locked(d,0);
	return 0;
}

static int rk_spi_setup(spi_device*spi){
	rk_spi*d;
	uint32_t control;
	if(
		!spi||!spi->controller||(d=spi->controller->data)==NULL||
		spi->chip_select>=RK_SPI_NATIVE_CS
	)return EINVAL;
	if((spi->mode&SPI_CS_HIGH)&&!d->cs_high_supported)return ENOTSUP;
	control=rk_spi_read(d,RK_SPI_CTRLR0);
	control&=~(RK_SPI_CR0_CPHA|RK_SPI_CR0_CPOL|
		RK_SPI_CR0_SOI(spi->chip_select));
	if(spi->mode&SPI_CPHA)control|=RK_SPI_CR0_CPHA;
	if(spi->mode&SPI_CPOL)control|=RK_SPI_CR0_CPOL;
	if(spi->mode&SPI_CS_HIGH)control|=RK_SPI_CR0_SOI(spi->chip_select);
	rk_spi_write(d,RK_SPI_CTRLR0,control);
	return 0;
}

static void rk_spi_set_cs(spi_device*spi,bool active){
	rk_spi*d;
	uint32_t select,mask;
	if(
		!spi||!spi->controller||(d=spi->controller->data)==NULL||
		spi->chip_select>=RK_SPI_NATIVE_CS
	)return;
	mask=BIT(spi->chip_select);
	select=rk_spi_read(d,RK_SPI_SER);
	if(active)select|=mask;
	else select&=~mask;
	rk_spi_write(d,RK_SPI_SER,select);
}

static int rk_spi_transfer_one(
	spi_controller*controller,spi_device*spi,spi_transfer*transfer
){
	rk_spi*d;
	uint32_t speed;
	uint8_t bits;
	size_t words;
	int r;
	if(!controller||!spi||!transfer||(d=controller->data)==NULL)return EINVAL;
	if(!transfer->len)return 0;
	if(transfer->len>RK_SPI_MAX_LENGTH||(!transfer->tx_buf&&!transfer->rx_buf))return EINVAL;
	bits=transfer->bits_per_word?:spi->bits_per_word;
	d->bytes_per_word=bits<=8U?1U:2U;
	if(transfer->len%d->bytes_per_word)return EINVAL;
	words=transfer->len/d->bytes_per_word;
	speed=transfer->speed_hz?:spi->max_speed_hz;
	if(!words||!speed)return EINVAL;
	if((r=rk_spi_configure(d,spi,transfer,bits,speed,words))!=0)return r;
	if(rk_spi_can_irq(d))return rk_spi_transfer_irq(d,transfer,words,bits,speed);
	return rk_spi_transfer_poll(d,transfer,words,bits,speed);
}

const spi_controller_ops rk_spi_ops={
	.setup=rk_spi_setup,
	.set_cs=rk_spi_set_cs,
	.transfer_one=rk_spi_transfer_one,
};

int rk_spi_alias_id(of_node*node){
	fdt tree=of_node_get_fdt(node);
	char target[512];
	int aliases,property;
	if(
		!tree||fdt_get_path(tree,node->node,target,sizeof(target))<0||
		(aliases=fdt_path_offset(tree,"/aliases"))<0
	)return -1;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		const char*name=NULL;
		const char*value;
		int length,id=0;
		value=fdt_getprop_by_offset(tree,property,&name,&length);
		if(
			!value||!name||length<=0||strncmp(name,"spi",3)||
			strcmp(value,target)||!name[3]
		)continue;
		for(size_t i=3;name[i];i++){
			if(name[i]<'0'||name[i]>'9'){
				id=-1;
				break;
			}
			id=id*10+(name[i]-'0');
		}
		if(id>=0)return id;
	}
	return -1;
}
