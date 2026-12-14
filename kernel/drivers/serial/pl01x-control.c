/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/firmware/acpi-input.h>
#include"pl01x-private.h"
#include"uart-control.h"

static uint32_t pl01x_control_mask(struct pl01x_port*port){
	if(!port->pl011||!port->mem32)return 0;
	return SERIAL_CONTROL_DTR|SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_LOOPBACK|SERIAL_CONTROL_HARDWARE_FLOW;
}

static uint32_t pl01x_fifo_depth(struct pl01x_port*port){
	if(port->fifo_depth)return port->fifo_depth;
	if(!port->pl011)return PL01X_FIFO_OLD;
	if(port->length<UART01X_PID2+sizeof(uint32_t))return 0;
	uint32_t revision=(pl01x_read(port,UART01X_PID2)>>PL01X_PID_REV_SHIFT)&PL010_LCRM_MASK;
	return revision<PL01X_FIFO_NEW_REV?PL01X_FIFO_OLD:PL01X_FIFO_NEW;
}

static int pl01x_configuration_read(struct pl01x_port*port,uint64_t rate,serial_configuration*configuration){
	if(port->pl011&&(!port->cr_valid||!port->mem32))return ENOTSUP;
	serial_configuration actual={0};
	uint32_t cr=pl01x_read(port,port->pl011?UART011_CR:UART010_CR);
	uint32_t lcr=pl01x_read(port,port->pl011?UART011_LCRH:UART010_LCRH);
	uint32_t divisor;
	uint64_t baud;
	if(!(cr&UART01X_CR_UARTEN))return ENODATA;
	if(port->pl011){
		if(!port->mem32)return ENOTSUP;
		uint32_t integer=pl01x_read(port,UART011_IBRD)&PL011_IBRD_MASK;
		uint32_t fraction=pl01x_read(port,UART011_FBRD)&PL011_FBRD_MASK;
		if(!integer)return ENODATA;
		if(rate>UINT64_MAX/4)return ERANGE;
		divisor=(integer<<6)|fraction;
		baud=rate*4/divisor;
	}else{
		divisor=((pl01x_read(port,UART010_LCRM)&PL010_LCRM_MASK)<<8)|(pl01x_read(port,UART010_LCRL)&PL010_LCRL_MASK);
		baud=rate/(16ULL*(divisor+1U));
	}
	if(!baud)return ENODATA;
	if(baud>UINT32_MAX)return ERANGE;
	actual.baud_rate=baud;
	actual.data_bits=5+((lcr&UART01X_LCRH_WLEN)>>UART01X_LCRH_WLEN_SHIFT);
	actual.stop_bits=lcr&UART01X_LCRH_STP2?SERIAL_STOP_TWO:SERIAL_STOP_ONE;
	actual.parity=SERIAL_PARITY_NONE;
	if(lcr&UART01X_LCRH_PEN){
		if(port->pl011&&(lcr&UART011_LCRH_SPS))
			actual.parity=lcr&UART01X_LCRH_EPS?SERIAL_PARITY_SPACE:SERIAL_PARITY_MARK;
		else actual.parity=lcr&UART01X_LCRH_EPS?SERIAL_PARITY_EVEN:SERIAL_PARITY_ODD;
	}
	actual.receive_fifo_depth=lcr&UART01X_LCRH_FEN?pl01x_fifo_depth(port):1;
	if(!actual.receive_fifo_depth)return ENOTSUP;
	actual.control_mask=pl01x_control_mask(port);
	actual.control_mask|=SERIAL_CONTROL_CTS|SERIAL_CONTROL_DSR|SERIAL_CONTROL_DCD|SERIAL_CONTROL_INPUT_EMPTY|SERIAL_CONTROL_OUTPUT_EMPTY;
	if(port->pl011)actual.control_mask|=SERIAL_CONTROL_RI;
	*configuration=actual;
	return 0;
}

static int pl01x_control_begin(device*dev,struct pl01x_port**output,uart_control_guard*guard,uint64_t*rate){
	struct pl01x_port*port=dev?dev->data:NULL;
	int r;
	if(!port||!port->base)return EINVAL;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	if(rate&&(r=uart_control_clock_rate(dev,"uartclk",true,rate)))goto fail;
	if((r=uart_control_trylock(guard,dev,&port->tx_lock,&port->rx_lock,&port->control_lock)))goto fail;
	*output=port;
	return 0;
	fail:
	mutex_unlock(&port->configuration_lock);
	return r;
}

static void pl01x_control_end(struct pl01x_port*port,uart_control_guard*guard){
	uart_control_unlock(guard);
	mutex_unlock(&port->configuration_lock);
}

int pl01x_get_configuration(device*dev,serial_configuration*configuration){
	struct pl01x_port*port;
	uart_control_guard guard;
	uint64_t rate;
	int r;
	if(!configuration)return EINVAL;
	if((r=pl01x_control_begin(dev,&port,&guard,&rate)))return r;
	r=pl01x_configuration_read(port,rate,configuration);
	pl01x_control_end(port,&guard);
	return r;
}

int pl01x_initialize_baud(device*dev){
	struct pl01x_port*port=dev?dev->data:NULL;
	serial_configuration configuration;
	uint64_t rate=0;
	int r;
	if(!port||!dev)return EINVAL;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	if(!__atomic_load_n(&port->counter_frequency,__ATOMIC_ACQUIRE))
		__atomic_store_n(&port->counter_frequency,pl01x_counter_frequency(),__ATOMIC_RELEASE);
	if(dev->acpi){
		const struct acpi_serial_info*info=dev->acpi->data;
		if(info&&info->valid&&info->uart_clock)rate=info->uart_clock;
	}
	if(!rate&&(r=uart_control_clock_rate(dev,"uartclk",true,&rate)))goto out;
	r=pl01x_configuration_read(port,rate,&configuration);
	if(!r)__atomic_store_n(&port->baud_rate,(uint32_t)configuration.baud_rate,__ATOMIC_RELEASE);
	out:
	mutex_unlock(&port->configuration_lock);
	return r;
}

static int pl01x_line_configuration(struct pl01x_port*port,const serial_configuration*requested,uint32_t*lcr){
	uint32_t bits=requested->data_bits?:UART_DEFAULT_DATA_BITS;
	uint32_t fifo=pl01x_fifo_depth(port);
	uint32_t depth=requested->receive_fifo_depth?:fifo;
	serial_parity parity=requested->parity==SERIAL_PARITY_DEFAULT?SERIAL_PARITY_NONE:requested->parity;
	serial_stop_bits stop=requested->stop_bits==SERIAL_STOP_DEFAULT?SERIAL_STOP_ONE:requested->stop_bits;
	if(bits<5||bits>8)return EINVAL;
	if(!depth)return ENOTSUP;
	if(depth!=1&&depth!=fifo)return ENOTSUP;
	*lcr=(bits-5)<<UART01X_LCRH_WLEN_SHIFT;
	if(depth>1)*lcr|=UART01X_LCRH_FEN;
	switch(stop){
		case SERIAL_STOP_ONE:break;
		case SERIAL_STOP_TWO:*lcr|=UART01X_LCRH_STP2;break;
		case SERIAL_STOP_ONE_HALF:return ENOTSUP;
		default:return EINVAL;
	}
	switch(parity){
		case SERIAL_PARITY_NONE:break;
		case SERIAL_PARITY_ODD:*lcr|=UART01X_LCRH_PEN;break;
		case SERIAL_PARITY_EVEN:*lcr|=UART01X_LCRH_PEN|UART01X_LCRH_EPS;break;
		case SERIAL_PARITY_MARK:
		case SERIAL_PARITY_SPACE:
			if(!port->pl011)return ENOTSUP;
			*lcr|=UART01X_LCRH_PEN|UART011_LCRH_SPS;
			if(parity==SERIAL_PARITY_SPACE)*lcr|=UART01X_LCRH_EPS;
			break;
		default:return EINVAL;
	}
	return 0;
}

static bool pl01x_configuration_busy(struct pl01x_port*port){
	uint32_t flags=pl01x_read(port,UART01X_FR);
	return !serial_ring_empty(&port->tx)||(flags&UART01X_FR_BUSY)||!(flags&UART01X_FR_RXFE);
}

static int pl01x_configuration_write(struct pl01x_port*port,uint64_t rate,const serial_configuration*requested){
	uint64_t baud=requested->baud_rate?:UART_DEFAULT_BAUD;
	uint64_t divisor;
	uint32_t lcr,cr;
	int r;
	if(port->pl011&&(!port->cr_valid||!port->mem32))return ENOTSUP;
	if((r=pl01x_line_configuration(port,requested,&lcr)))return r;
	if(!baud||baud>rate/16)return ERANGE;
	if(port->pl011){
		if(rate>UINT64_MAX/4)return ERANGE;
		divisor=uart_control_divide_round(rate*4,baud);
		if(divisor<64||divisor>((PL011_IBRD_MASK<<6)|PL011_FBRD_MASK))return ERANGE;
	}else{
		divisor=uart_control_divide_round(rate,16*baud);
		if(!divisor||divisor>PL010_DIVISOR_MASK+1)return ERANGE;
		divisor--;
	}
	if(pl01x_configuration_busy(port))return EBUSY;
	size_t cr_offset=port->pl011?UART011_CR:UART010_CR;
	size_t lcr_offset=port->pl011?UART011_LCRH:UART010_LCRH;
	cr=pl01x_read(port,cr_offset);
	uint32_t old_lcr=pl01x_read(port,lcr_offset);
	uint32_t old_cr=cr;
	uint32_t old_high=pl01x_read(port,port->pl011?UART011_IBRD:UART010_LCRM);
	uint32_t old_low=pl01x_read(port,port->pl011?UART011_FBRD:UART010_LCRL);
	lcr|=old_lcr&UART01X_LCRH_BRK;
	pl01x_write(port,cr_offset,cr&~UART01X_CR_UARTEN);
	if(pl01x_read(port,cr_offset)&UART01X_CR_UARTEN){
		pl01x_write(port,cr_offset,old_cr);
		return EIO;
	}
	/* A byte may arrive between the initial check and disabling the receiver. */
	if(pl01x_configuration_busy(port)){
		pl01x_write(port,cr_offset,cr);
		return EBUSY;
	}
	if(port->pl011){
		pl01x_write(port,UART011_IBRD,divisor>>6);
		pl01x_write(port,UART011_FBRD,divisor&PL011_FBRD_MASK);
		cr|=UART011_CR_TXE|UART011_CR_RXE;
	}else{
		pl01x_write(port,UART010_LCRM,divisor>>8);
		pl01x_write(port,UART010_LCRL,divisor&PL010_LCRL_MASK);
	}
	/* LCRH commits the divisor update on both PrimeCell variants. */
	pl01x_write(port,lcr_offset,lcr);
	cr|=UART01X_CR_UARTEN;
	pl01x_write(port,cr_offset,cr);
	uint32_t readback_high=pl01x_read(port,port->pl011?UART011_IBRD:UART010_LCRM);
	uint32_t readback_low=pl01x_read(port,port->pl011?UART011_FBRD:UART010_LCRL);
	uint32_t readback=port->pl011?((readback_high&PL011_IBRD_MASK)<<6)|(readback_low&PL011_FBRD_MASK):
		((readback_high&PL010_LCRM_MASK)<<8)|(readback_low&PL010_LCRL_MASK);
	if(readback!=divisor||pl01x_read(port,lcr_offset)!=lcr||pl01x_read(port,cr_offset)!=cr){
		pl01x_write(port,cr_offset,old_cr&~UART01X_CR_UARTEN);
		pl01x_write(port,port->pl011?UART011_IBRD:UART010_LCRM,old_high);
		pl01x_write(port,port->pl011?UART011_FBRD:UART010_LCRL,old_low);
		pl01x_write(port,lcr_offset,old_lcr);
		pl01x_write(port,cr_offset,old_cr);
		return EIO;
	}
	if(!port->pl011)port->irq_mask=cr;
	return 0;
}

int pl01x_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual){
	struct pl01x_port*port;
	uart_control_guard guard;
	uint64_t rate;
	int r;
	if(!requested||!actual)return EINVAL;
	if((r=pl01x_control_begin(dev,&port,&guard,&rate)))return r;
	r=pl01x_configuration_write(port,rate,requested);
	if(!r)r=pl01x_configuration_read(port,rate,actual);
	if(!r)__atomic_store_n(&port->baud_rate,(uint32_t)actual->baud_rate,__ATOMIC_RELEASE);
	pl01x_control_end(port,&guard);
	return r;
}

int pl01x_get_control(device*dev,uint32_t*control){
	struct pl01x_port*port;
	uart_control_guard guard;
	uint32_t value=0;
	int r;
	if(!control)return EINVAL;
	if((r=pl01x_control_begin(dev,&port,&guard,NULL)))return r;
	if(port->pl011&&!port->mem32){
		r=ENOTSUP;
		goto out;
	}
	uint32_t flags=pl01x_read(port,UART01X_FR);
	if(flags&UART01X_FR_CTS)value|=SERIAL_CONTROL_CTS;
	if(flags&UART01X_FR_DSR)value|=SERIAL_CONTROL_DSR;
	if(flags&UART01X_FR_DCD)value|=SERIAL_CONTROL_DCD;
	if((flags&UART01X_FR_RXFE)&&serial_ring_empty(&port->rx))value|=SERIAL_CONTROL_INPUT_EMPTY;
	if(!(flags&UART01X_FR_BUSY)&&(flags&UART01X_FR_TXFE)&&serial_ring_empty(&port->tx))value|=SERIAL_CONTROL_OUTPUT_EMPTY;
	if(port->pl011){
		uint32_t cr=pl01x_read(port,UART011_CR);
		if(flags&UART011_FR_RI)value|=SERIAL_CONTROL_RI;
		if(cr&UART011_CR_DTR)value|=SERIAL_CONTROL_DTR;
		if(cr&UART011_CR_RTS)value|=SERIAL_CONTROL_RTS;
		if(cr&UART011_CR_LBE)value|=SERIAL_CONTROL_HARDWARE_LOOPBACK;
		if((cr&(UART011_CR_CTSEN|UART011_CR_RTSEN))==(UART011_CR_CTSEN|UART011_CR_RTSEN))value|=SERIAL_CONTROL_HARDWARE_FLOW;
	}
	*control=value;
	out:
	pl01x_control_end(port,&guard);
	return r;
}

int pl01x_set_control(device*dev,uint32_t control){
	struct pl01x_port*port;
	uart_control_guard guard;
	int r;
	if((r=pl01x_control_begin(dev,&port,&guard,NULL)))return r;
	if(control&~pl01x_control_mask(port)){
		r=ENOTSUP;
		goto out;
	}
	if(port->pl011&&port->mem32){
		uint32_t cr=pl01x_read(port,UART011_CR);
		uint32_t next=cr&~(UART011_CR_DTR|UART011_CR_RTS|UART011_CR_LBE|UART011_CR_CTSEN|UART011_CR_RTSEN);
		if(control&SERIAL_CONTROL_DTR)next|=UART011_CR_DTR;
		if(control&SERIAL_CONTROL_RTS)next|=UART011_CR_RTS;
		if(control&SERIAL_CONTROL_HARDWARE_LOOPBACK)next|=UART011_CR_LBE;
		if(control&SERIAL_CONTROL_HARDWARE_FLOW)next|=UART011_CR_CTSEN|UART011_CR_RTSEN;
		if(((cr^next)&UART011_CR_LBE)&&pl01x_configuration_busy(port))r=EBUSY;
		else{
			pl01x_write(port,UART011_CR,next);
			if(pl01x_read(port,UART011_CR)!=next){
				pl01x_write(port,UART011_CR,cr);
				r=EIO;
			}
		}
	}
	out:
	pl01x_control_end(port,&guard);
	return r;
}
