/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ns16550-private.h"
#include"uart-control.h"

static bool ns16550_has_ext(struct ns16550_port*port,size_t offset){
	if(port->kind!=NS16550_KIND_DW||port->offset>port->length)return false;
	if(port->offset%sizeof(uint32_t))return false;
	return offset<=port->length-port->offset&&sizeof(uint32_t)<=port->length-port->offset-offset;
}

static uint32_t ns16550_read_ext(struct ns16550_port*port,size_t offset){
	return mmio_read32((uint8_t*)port->base+port->offset+offset);
}

static uint32_t ns16550_fifo_depth(struct ns16550_port*port){
	if(port->kind==NS16550_KIND_LEGACY)return 1;
	if(port->fifo_depth)return port->fifo_depth;
	switch(port->kind){
		case NS16550_KIND_FIFO:return 16;
		case NS16550_KIND_TEGRA:return 32;
		case NS16550_KIND_INGENIC:return 64;
		case NS16550_KIND_DW:
			if(ns16550_has_ext(port,DW_UART_CPR)){
				uint32_t cpr=ns16550_read_ext(port,DW_UART_CPR);
				return ((cpr>>DW_UART_CPR_FIFO_SHIFT)&DW_UART_CPR_FIFO_MASK)*16;
			}
			return 0;
		default:return 1;
	}
}

static uint32_t ns16550_control_mask(struct ns16550_port*port){
	uint32_t mask=SERIAL_CONTROL_DTR|SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_LOOPBACK;
	if(ns16550_has_ext(port,DW_UART_CPR)&&(ns16550_read_ext(port,DW_UART_CPR)&DW_UART_CPR_AFE))
		mask|=SERIAL_CONTROL_HARDWARE_FLOW;
	return mask;
}

static int ns16550_divisor_accessible(struct ns16550_port*port){
	if(port->kind!=NS16550_KIND_DW)return 0;
	/* BUSY-sensitive DLAB writes require a destructive idle sequence in Linux. */
	if(!port->dw_16550_compatible)return ENOTSUP;
	/* A nonzero DLF needs its hardware width; do not invent an integer baud. */
	if(!ns16550_has_ext(port,DW_UART_DLF))return ENOTSUP;
	if(ns16550_read_ext(port,DW_UART_DLF))return ENOTSUP;
	return 0;
}

static int ns16550_divisor_read(struct ns16550_port*port,uint32_t lcr,uint32_t*divisor){
	if(lcr&NS16550_LCR_DLAB)return EBUSY;
	ns16550_write(port,NS16550_LCR,lcr|NS16550_LCR_DLAB);
	if(ns16550_read(port,NS16550_LCR)!=(lcr|NS16550_LCR_DLAB)){
		ns16550_write(port,NS16550_LCR,lcr);
		return EIO;
	}
	*divisor=(ns16550_read(port,NS16550_DLL)&NS16550_DIVISOR_BYTE_MASK)|
		((ns16550_read(port,NS16550_DLM)&NS16550_DIVISOR_BYTE_MASK)<<8);
	ns16550_write(port,NS16550_LCR,lcr);
	if(ns16550_read(port,NS16550_LCR)!=lcr)return EIO;
	return 0;
}

static int ns16550_configuration_read(struct ns16550_port*port,uint64_t rate,serial_configuration*configuration){
	serial_configuration actual={0};
	uint32_t lcr,divisor;
	int r;
	if((r=ns16550_divisor_accessible(port)))return r;
	/* Reading IIR acknowledges THRE; do not consume a queued TX wakeup. */
	if(!serial_ring_empty(&port->tx))return EBUSY;
	lcr=ns16550_read(port,NS16550_LCR);
	if((r=ns16550_divisor_read(port,lcr,&divisor)))return r;
	if(!divisor)return ENODATA;
	actual.baud_rate=rate/(16U*divisor);
	if(!actual.baud_rate)return ENODATA;
	actual.data_bits=5+(lcr&NS16550_LCR_WLEN);
	actual.stop_bits=SERIAL_STOP_ONE;
	if(lcr&NS16550_LCR_STOP)
		actual.stop_bits=actual.data_bits==5?SERIAL_STOP_ONE_HALF:SERIAL_STOP_TWO;
	actual.parity=SERIAL_PARITY_NONE;
	if(lcr&NS16550_LCR_PEN){
		if(lcr&NS16550_LCR_STICK)
			actual.parity=lcr&NS16550_LCR_EPS?SERIAL_PARITY_SPACE:SERIAL_PARITY_MARK;
		else actual.parity=lcr&NS16550_LCR_EPS?SERIAL_PARITY_EVEN:SERIAL_PARITY_ODD;
	}
	uint32_t iir=ns16550_read(port,NS16550_IIR);
	actual.receive_fifo_depth=(iir&NS16550_IIR_FIFO)==NS16550_IIR_FIFO?ns16550_fifo_depth(port):1;
	if(!actual.receive_fifo_depth)return ENOTSUP;
	actual.control_mask=ns16550_control_mask(port);
	actual.control_mask|=SERIAL_CONTROL_CTS|SERIAL_CONTROL_DSR|SERIAL_CONTROL_RI|SERIAL_CONTROL_DCD|
		SERIAL_CONTROL_INPUT_EMPTY|SERIAL_CONTROL_OUTPUT_EMPTY;
	*configuration=actual;
	return 0;
}

static int ns16550_control_begin(device*dev,struct ns16550_port**output,uart_control_guard*guard,uint64_t*rate){
	struct ns16550_port*port=dev?dev->data:NULL;
	int r;
	if(!port||!port->base)return EINVAL;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	const char*clock_name=port->kind==NS16550_KIND_INGENIC?"baud":"baudclk";
	bool index_fallback=port->kind!=NS16550_KIND_INGENIC;
	if(rate){
		if(port->port_io)*rate=1843200;
		else if((r=uart_control_clock_rate(dev,clock_name,index_fallback,rate)))goto fail;
	}
	if((r=uart_control_trylock(guard,dev,&port->tx_lock,&port->rx_lock,&port->control_lock)))goto fail;
	*output=port;
	return 0;
	fail:
	mutex_unlock(&port->configuration_lock);
	return r;
}

static void ns16550_control_end(struct ns16550_port*port,uart_control_guard*guard){
	uart_control_unlock(guard);
	mutex_unlock(&port->configuration_lock);
}

int ns16550_get_configuration(device*dev,serial_configuration*configuration){
	struct ns16550_port*port;
	uart_control_guard guard;
	uint64_t rate;
	int r;
	if(!configuration)return EINVAL;
	if((r=ns16550_control_begin(dev,&port,&guard,&rate)))return r;
	r=ns16550_configuration_read(port,rate,configuration);
	ns16550_control_end(port,&guard);
	return r;
}

static int ns16550_line_configuration(struct ns16550_port*port,const serial_configuration*requested,uint32_t*lcr,bool*fifo){
	uint32_t bits=requested->data_bits?:UART_DEFAULT_DATA_BITS;
	uint32_t capacity=ns16550_fifo_depth(port);
	uint32_t depth=requested->receive_fifo_depth?:capacity;
	serial_parity parity=requested->parity==SERIAL_PARITY_DEFAULT?SERIAL_PARITY_NONE:requested->parity;
	serial_stop_bits stop=requested->stop_bits==SERIAL_STOP_DEFAULT?SERIAL_STOP_ONE:requested->stop_bits;
	if(bits<5||bits>8)return EINVAL;
	if(!depth)return ENOTSUP;
	if(depth!=1&&depth!=capacity)return ENOTSUP;
	*fifo=depth>1;
	*lcr=bits-5;
	switch(stop){
		case SERIAL_STOP_ONE:break;
		case SERIAL_STOP_ONE_HALF:
			if(bits!=5)return ENOTSUP;
			*lcr|=NS16550_LCR_STOP;
			break;
		case SERIAL_STOP_TWO:
			if(bits==5)return ENOTSUP;
			*lcr|=NS16550_LCR_STOP;
			break;
		default:return EINVAL;
	}
	switch(parity){
		case SERIAL_PARITY_NONE:break;
		case SERIAL_PARITY_ODD:*lcr|=NS16550_LCR_PEN;break;
		case SERIAL_PARITY_EVEN:*lcr|=NS16550_LCR_PEN|NS16550_LCR_EPS;break;
		case SERIAL_PARITY_MARK:*lcr|=NS16550_LCR_PEN|NS16550_LCR_STICK;break;
		case SERIAL_PARITY_SPACE:*lcr|=NS16550_LCR_PEN|NS16550_LCR_STICK|NS16550_LCR_EPS;break;
		default:return EINVAL;
	}
	return 0;
}

static bool ns16550_configuration_busy(struct ns16550_port*port){
	uint32_t lsr=ns16550_read(port,NS16550_LSR);
	return !serial_ring_empty(&port->tx)||!(lsr&NS16550_LSR_TEMT)||(lsr&NS16550_LSR_DR);
}

static int ns16550_configuration_restore(struct ns16550_port*port,uint32_t lcr,uint32_t divisor){
	int r=0;
	ns16550_write(port,NS16550_LCR,lcr|NS16550_LCR_DLAB);
	if(ns16550_read(port,NS16550_LCR)!=(lcr|NS16550_LCR_DLAB)){
		ns16550_write(port,NS16550_LCR,lcr);
		return EIO;
	}
	ns16550_write(port,NS16550_DLL,divisor&NS16550_DIVISOR_BYTE_MASK);
	ns16550_write(port,NS16550_DLM,divisor>>8);
	uint32_t readback=(ns16550_read(port,NS16550_DLL)&NS16550_DIVISOR_BYTE_MASK)|
		((ns16550_read(port,NS16550_DLM)&NS16550_DIVISOR_BYTE_MASK)<<8);
	if(readback!=divisor)r=EIO;
	ns16550_write(port,NS16550_LCR,lcr);
	if(ns16550_read(port,NS16550_LCR)!=lcr)r=EIO;
	return r;
}

static int ns16550_configuration_write(struct ns16550_port*port,uint64_t rate,const serial_configuration*requested){
	uint64_t baud=requested->baud_rate?:UART_DEFAULT_BAUD;
	uint64_t divisor;
	uint32_t lcr,old_lcr,old_divisor;
	bool fifo;
	int r;
	if((r=ns16550_divisor_accessible(port)))return r;
	if((r=ns16550_line_configuration(port,requested,&lcr,&fifo)))return r;
	if(baud>rate/16)return ERANGE;
	divisor=uart_control_divide_round(rate,16*baud);
	if(!divisor||divisor>NS16550_DIVISOR_MASK)return ERANGE;
	if(ns16550_configuration_busy(port))return EBUSY;
	old_lcr=ns16550_read(port,NS16550_LCR);
	if((r=ns16550_divisor_read(port,old_lcr,&old_divisor)))return r;
	lcr|=old_lcr&NS16550_LCR_BREAK;
	uint32_t iir=ns16550_read(port,NS16550_IIR);
	bool was_fifo=(iir&NS16550_IIR_FIFO)==NS16550_IIR_FIFO;
	/* Preserve IER, MCR and RX/TX rings while the divisor bank is selected. */
	ns16550_write(port,NS16550_LCR,lcr|NS16550_LCR_DLAB);
	if(ns16550_read(port,NS16550_LCR)!=(lcr|NS16550_LCR_DLAB)){
		ns16550_write(port,NS16550_LCR,old_lcr);
		return EIO;
	}
	ns16550_write(port,NS16550_DLL,divisor&NS16550_DIVISOR_BYTE_MASK);
	ns16550_write(port,NS16550_DLM,divisor>>8);
	uint32_t readback=(ns16550_read(port,NS16550_DLL)&NS16550_DIVISOR_BYTE_MASK)|
		((ns16550_read(port,NS16550_DLM)&NS16550_DIVISOR_BYTE_MASK)<<8);
	if(readback!=divisor){
		ns16550_write(port,NS16550_DLL,old_divisor&NS16550_DIVISOR_BYTE_MASK);
		ns16550_write(port,NS16550_DLM,old_divisor>>8);
		r=EIO;
	}
	ns16550_write(port,NS16550_LCR,r?old_lcr:lcr);
	if(ns16550_read(port,NS16550_LCR)!=(r?old_lcr:lcr)){
		ns16550_configuration_restore(port,old_lcr,old_divisor);
		return EIO;
	}
	if(r)return r;
	/* FCR is write-only. Keep its existing trigger settings when FIFO mode is unchanged. */
	if(fifo!=was_fifo){
		if(ns16550_configuration_busy(port)){
			/* Do not clear a byte received while updating the line attributes. */
			if(ns16550_configuration_restore(port,old_lcr,old_divisor))return EIO;
			return EBUSY;
		}
		uint32_t fcr=fifo?NS16550_FCR_ENABLE:0;
		if(port->kind==NS16550_KIND_INGENIC)fcr|=NS16550_FCR_UME;
		ns16550_write(port,NS16550_FCR,fcr);
		iir=ns16550_read(port,NS16550_IIR);
		if(((iir&NS16550_IIR_FIFO)==NS16550_IIR_FIFO)!=fifo){
			ns16550_configuration_restore(port,old_lcr,old_divisor);
			return EIO;
		}
	}
	return 0;
}

int ns16550_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual){
	struct ns16550_port*port;
	uart_control_guard guard;
	uint64_t rate;
	int r;
	if(!requested||!actual)return EINVAL;
	if((r=ns16550_control_begin(dev,&port,&guard,&rate)))return r;
	if(!(r=ns16550_configuration_write(port,rate,requested)))r=ns16550_configuration_read(port,rate,actual);
	ns16550_control_end(port,&guard);
	return r;
}

int ns16550_get_control(device*dev,uint32_t*control){
	struct ns16550_port*port;
	uart_control_guard guard;
	uint32_t value=0;
	int r;
	if(!control)return EINVAL;
	if((r=ns16550_control_begin(dev,&port,&guard,NULL)))return r;
	uint32_t mcr=ns16550_read(port,NS16550_MCR);
	uint32_t msr=ns16550_read(port,NS16550_MSR);
	uint32_t lsr=ns16550_read(port,NS16550_LSR);
	if(mcr&NS16550_MCR_DTR)value|=SERIAL_CONTROL_DTR;
	if(mcr&NS16550_MCR_RTS)value|=SERIAL_CONTROL_RTS;
	if(mcr&NS16550_MCR_LOOP)value|=SERIAL_CONTROL_HARDWARE_LOOPBACK;
	if((mcr&NS16550_MCR_AFE)&&(ns16550_control_mask(port)&SERIAL_CONTROL_HARDWARE_FLOW))value|=SERIAL_CONTROL_HARDWARE_FLOW;
	if(msr&NS16550_MSR_CTS)value|=SERIAL_CONTROL_CTS;
	if(msr&NS16550_MSR_DSR)value|=SERIAL_CONTROL_DSR;
	if(msr&NS16550_MSR_RI)value|=SERIAL_CONTROL_RI;
	if(msr&NS16550_MSR_DCD)value|=SERIAL_CONTROL_DCD;
	if(!(lsr&NS16550_LSR_DR)&&serial_ring_empty(&port->rx))value|=SERIAL_CONTROL_INPUT_EMPTY;
	if((lsr&NS16550_LSR_TEMT)&&serial_ring_empty(&port->tx))value|=SERIAL_CONTROL_OUTPUT_EMPTY;
	*control=value;
	ns16550_control_end(port,&guard);
	return 0;
}

int ns16550_set_control(device*dev,uint32_t control){
	struct ns16550_port*port;
	uart_control_guard guard;
	int r;
	if((r=ns16550_control_begin(dev,&port,&guard,NULL)))return r;
	uint32_t mask=ns16550_control_mask(port);
	if(control&~mask){
		r=ENOTSUP;
		goto out;
	}
	uint32_t mcr=ns16550_read(port,NS16550_MCR);
	uint32_t writable=NS16550_MCR_DTR|NS16550_MCR_RTS|NS16550_MCR_LOOP;
	if(mask&SERIAL_CONTROL_HARDWARE_FLOW)writable|=NS16550_MCR_AFE;
	uint32_t next=mcr&~writable;
	if(control&SERIAL_CONTROL_DTR)next|=NS16550_MCR_DTR;
	if(control&SERIAL_CONTROL_RTS)next|=NS16550_MCR_RTS;
	if(control&SERIAL_CONTROL_HARDWARE_LOOPBACK)next|=NS16550_MCR_LOOP;
	if(control&SERIAL_CONTROL_HARDWARE_FLOW)next|=NS16550_MCR_AFE;
	if(((mcr^next)&NS16550_MCR_LOOP)&&ns16550_configuration_busy(port))r=EBUSY;
	else{
		ns16550_write(port,NS16550_MCR,next);
		if(ns16550_read(port,NS16550_MCR)!=next){
			ns16550_write(port,NS16550_MCR,mcr);
			r=EIO;
		}
	}
	out:
	ns16550_control_end(port,&guard);
	return r;
}
