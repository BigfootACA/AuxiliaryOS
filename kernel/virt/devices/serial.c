/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The host side of an emulated UART: bounded receive and transmit FIFOs,
 * backend file or console references, and one work item that moves bytes
 * without ever making a guest access wait for a host stream.
 */

#define TAG "virt-uart"
#include"serial-private.h"
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/task/poll.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define SERIAL_WORK_MS 10U

static bool view_key_allowed(const char*const*keys,size_t count,
	const char*key,size_t len){
	for(size_t i=0;i<count;i++)
		if(strlen(keys[i])==len&&!memcmp(keys[i],key,len))return true;
	return false;
}

static bool view_map_keys(ipcbus_view map,const char*const*keys,size_t count){
	if(ipcbus_view_type(map)!=IPCBUS_TYPE_MAP)return false;
	for(size_t i=0;i<ipcbus_view_count(map);i++){
		const char*key=ipcbus_view_key_at(map,i,NULL);
		if(!key||!view_key_allowed(keys,count,key,strlen(key)))return false;
	}
	return true;
}

/* An FD value names its entry in the request's transferred file vector.
 * The view has no user fd table: the files are already in the open. */
static int view_file_index(ipcbus_view value,size_t nfiles){
	uint32_t index;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_FD||!value.at)return -1;
	memcpy(&index,value.at+4,sizeof(index));
	return index<nfiles?(int)index:-1;
}

static int take_file(ipcbus_view value,file*const*files,size_t nfiles,
	file**out,file_flag access){
	int index=view_file_index(value,nfiles);
	if(index<0||!files[index]||files[index]->type==FILE_FOLDER||
		file_is_epoll(files[index])||!has_bit(files[index]->flags,access)||
		!file_can_poll(files[index])||!(*out=file_ref(files[index])))return EINVAL;
	return 0;
}

int virt_uart_parse_backend(const virt_device_open*open,
	virt_uart_backend*backend){
	static const char*const keys[]={"input","output","stream","null"};
	ipcbus_view value=ipcbus_view_get(open->request,"backend");
	ipcbus_view input,output,stream,null;
	file*in=NULL,*out=NULL;
	bool null_value;
	int r=0;
	if(!backend||!open)return EINVAL;
	*backend=(virt_uart_backend){0};
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		!view_map_keys(value,keys,ARRAY_SIZE(keys)))return EINVAL;
	null=ipcbus_view_get(value,"null");
	input=ipcbus_view_get(value,"input");
	output=ipcbus_view_get(value,"output");
	stream=ipcbus_view_get(value,"stream");
	if(null.at){
		if(ipcbus_view_count(value)!=1||!ipcbus_view_bool(null,&null_value)||
			!null_value)return EINVAL;
		backend->null=true;
		return 0;
	}
	if(stream.at){
		if(ipcbus_view_count(value)!=1)return EINVAL;
		if((r=take_file(stream,open->files,open->nfiles,&in,
			FILE_READ|FILE_WRITE)))return r;
		r = virt_console_from_stream(in, &backend->console);
		if (r != ENOTTY) {
			file_unref(in);
			return r;
		}
		out=file_ref(in);
	}else{
		if(ipcbus_view_count(value)>2)return EINVAL;
		if(input.at&&!ipcbus_view_is_null(input)&&
			(r=take_file(input,open->files,open->nfiles,&in,FILE_READ)))return r;
		if(output.at&&(r=take_file(output,open->files,open->nfiles,&out,
			FILE_WRITE))){
			if(in)file_unref(in);
			return r;
		}
		if(!input.at&&!output.at)return EINVAL;
	}
	backend->input=in;
	backend->output=out;
	return 0;
}

void virt_uart_put_backend(virt_uart_backend*backend){
	if(!backend)return;
	if(backend->input)file_unref(backend->input);
	if(backend->output)file_unref(backend->output);
	if(backend->console)virt_console_put(backend->console);
	*backend=(virt_uart_backend){0};
}

static int option_int(ipcbus_view options,const char*key,int64_t*out,
	int64_t fallback){
	ipcbus_view value=ipcbus_view_get(options,key);
	if(!value.at){
		*out=fallback;
		return 0;
	}
	return ipcbus_view_int(value,out)?0:EINVAL;
}

int virt_uart_parse_options(const virt_device_open*open,bool ns16550,
	virt_uart_options*options){
	static const char*const keys[]={"clock-hz","baud","reg-shift","io-width"};
	ipcbus_view value=ipcbus_view_get(open->request,"options");
	int64_t clock,baud,shift,width;
	uint64_t divisor,max_divisor;
	int r;
	if(!options||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
		!view_map_keys(value,keys,ARRAY_SIZE(keys)))return EINVAL;
	if((r=option_int(value,"clock-hz",&clock,ns16550?1843200:24000000))||
		(r=option_int(value,"baud",&baud,115200))||
		(r=option_int(value,"reg-shift",&shift,0))||
		(r=option_int(value,"io-width",&width,ns16550?1:4)))return r;
	if(clock<=0||baud<=0)return EINVAL;
	if(ns16550){
		if(!((shift==0&&width==1)||(shift==2&&width==4)))return EINVAL;
		max_divisor=UINT16_MAX;
	}else{
		if(shift!=0||width!=4)return EINVAL;
		max_divisor=UINT16_MAX;
	}
	divisor=(uint64_t)clock/(16ULL*(uint64_t)baud);
	if(!divisor||divisor>max_divisor)return EINVAL;
	*options=(virt_uart_options){.clock_hz=(uint64_t)clock,
		.baud=(uint64_t)baud,.reg_shift=(unsigned)shift,
		.io_width=(unsigned)width};
	return 0;
}

size_t virt_uart_rx_push_locked(virt_uart*uart,const uint8_t*data,size_t len){
	size_t put=MIN(len,(size_t)uart->rx_limit-uart->rx_count);
	for(size_t i=0;i<put;i++){
		size_t at=(uart->rx_head+uart->rx_count+i)%VIRT_UART_FIFO;
		uart->rx[at]=data[i];
	}
	uart->rx_count+=put;
	uart->rx_bytes+=put;
	if(put<len)uart->rx_dropped+=len-put;
	if(put){
		uart->last_rx_ns=timer_read_milliseconds()*UINT64_C(1000000);
		uart->rx_timeout_latched=false;
	}
	return put;
}

size_t virt_uart_rx_pop_locked(virt_uart*uart,uint8_t*dst,size_t len){
	size_t got=MIN(len,uart->rx_count);
	for(size_t i=0;i<got;i++){
		dst[i]=uart->rx[uart->rx_head];
		uart->rx_head=(uart->rx_head+1)%VIRT_UART_FIFO;
	}
	uart->rx_count-=got;
	if(got)uart->last_rx_ns=timer_read_milliseconds()*UINT64_C(1000000);
	return got;
}

size_t virt_uart_tx_push_locked(virt_uart*uart,const uint8_t*data,size_t len){
	size_t put=MIN(len,(size_t)uart->tx_limit-uart->tx_count);
	for(size_t i=0;i<put;i++){
		size_t at=(uart->tx_head+uart->tx_count+i)%VIRT_UART_FIFO;
		uart->tx[at]=data[i];
	}
	uart->tx_count+=put;
	uart->tx_bytes+=put;
	uart->tx_busy+=put;
	if(put<len)uart->tx_dropped+=len-put;
	return put;
}

bool virt_uart_tx_full_locked(virt_uart*uart){
	return uart->tx_count>=uart->tx_limit;
}

unsigned virt_uart_tx_count_locked(virt_uart*uart){
	return uart->tx_count;
}

unsigned virt_uart_rx_count_locked(virt_uart*uart){
	return uart->rx_count;
}

bool virt_uart_rx_timeout_locked(virt_uart*uart){
	uint64_t timeout;
	if(!uart->rx_count||!uart->ops->timeout_ns)return false;
	if(uart->rx_timeout_latched)return true;
	timeout=uart->ops->timeout_ns(uart);
	if(timer_read_milliseconds()*UINT64_C(1000000)-uart->last_rx_ns>=timeout){
		uart->rx_timeout_latched=true;
		return true;
	}
	return false;
}

static int backend_read(virt_uart*uart,uint8_t*data,size_t size,size_t*read,
	bool*eof){
	uint32_t mask;
	int r;
	*read=0;
	if(!size)return 0;
	if(uart->backend.null){
		*eof=true;
		return 0;
	}
	if(uart->backend.console){
		r=virt_console_read(uart->backend.console,data,size,read,true,0);
		*eof=virt_console_ended(uart->backend.console);
		return r == EAGAIN || r == EINTR ? 0 : r;
	}
	if(!uart->backend.input)return 0;
	mask=file_poll(uart->backend.input,NULL);
	if(mask&(POLLERR|POLLHUP|POLLNVAL))*eof=true;
	if(!(mask&(POLLIN|POLLRDNORM)))return 0;
	r=file_read(uart->backend.input,data,size,read);
	if(*read)return 0;
	if(r==EAGAIN||r==EINTR)return 0;
	if(r)return r;
	*eof=true;
	return 0;
}

static int backend_write(virt_uart*uart,const uint8_t*data,size_t size,
	size_t*written){
	uint32_t mask;
	int r;
	*written=0;
	if(!size)return 0;
	if(uart->backend.null){
		*written=size;
		return 0;
	}
	if(uart->backend.console)
		return virt_console_write(uart->backend.console,data,size,written);
	if(!uart->backend.output)return ENOTSUP;
	mask=file_poll(uart->backend.output,NULL);
	if(mask&(POLLERR|POLLHUP|POLLNVAL))return EIO;
	if(!(mask&(POLLOUT|POLLWRNORM)))return 0;
	r=file_write(uart->backend.output,data,size,written);
	if(r==EAGAIN||r==EINTR)return 0;
	return r;
}

#ifdef CONFIG_SELFTEST
void(*virt_uart_test_written)(void);
#endif

void virt_uart_tx_clear_locked(virt_uart*uart){
	uart->tx_head=uart->tx_count=uart->tx_sending=0;
	uart->tx_busy=0;
}

static void uart_work(work_struct*work){
	virt_uart*u=container_of(work,virt_uart,work.work);
	uint8_t rx[VIRT_UART_FIFO],tx[VIRT_UART_FIFO];
	size_t rx_capacity=0,tx_size=0,got=0,put=0;
	bool rx_eof=false,again;
	int r=0;
	spinlock_lock(&u->lock);
	if(u->stopping||u->stopped){
		spinlock_unlock(&u->lock);
		return;
	}
	if(u->rx_enabled&&!u->rx_eof&&!u->failed)
		rx_capacity=u->rx_limit-u->rx_count;
	if(u->tx_enabled&&u->tx_count&&!u->failed){
		tx_size=u->tx_count;
		for(size_t i=0;i<tx_size;i++)
			tx[i]=u->tx[(u->tx_head+i)%VIRT_UART_FIFO];
	}
	u->tx_sending=tx_size;
	spinlock_unlock(&u->lock);
	if(rx_capacity){
		r=backend_read(u,rx,rx_capacity,&got,&rx_eof);
		if(r<0)r=-r;
	}
	if(!r&&tx_size){
		r=backend_write(u,tx,tx_size,&put);
		if(r<0)r=-r;
	}
#ifdef CONFIG_SELFTEST
	if(put&&virt_uart_test_written)virt_uart_test_written();
#endif
	spinlock_lock(&u->lock);
	if(got)virt_uart_rx_push_locked(u,rx,got);
	if(rx_eof)u->rx_eof=true;
	/* What the FIFO has now came after the guest emptied it. */
	put=MIN(put,u->tx_sending);
	u->tx_sending=0;
	if(put){
		u->tx_head=(u->tx_head+put)%VIRT_UART_FIFO;
		u->tx_count-=put;
		u->tx_busy-=MIN(u->tx_busy,(uint64_t)put);
	}
	if(r){
		u->failed=true;
		u->error=r;
		u->tx_dropped+=u->tx_count;
		virt_uart_tx_clear_locked(u);
	}
	again=!u->stopping&&!u->stopped&&!u->failed&&
		((u->rx_enabled&&!u->rx_eof)||u->tx_count||u->tx_busy);
	spinlock_unlock(&u->lock);
	virt_uart_update_irq(u);
	if(again)mod_delayed_work(system_wq,&u->work,SERIAL_WORK_MS);
}

void virt_uart_kick(virt_uart*uart){
	if(!uart)return;
	spinlock_lock(&uart->lock);
	if(uart->stopping||uart->stopped){
		spinlock_unlock(&uart->lock);
		return;
	}
	spinlock_unlock(&uart->lock);
	mod_delayed_work(system_wq,&uart->work,0);
}

void virt_uart_update_irq(virt_uart*uart){
	bool level=false;
	if(!uart)return;
	spinlock_lock(&uart->lock);
	if(uart->ops->irq_level)level=uart->ops->irq_level(uart);
	spinlock_unlock(&uart->lock);
	if(level!=__atomic_load_n(&uart->dev->irq_level,__ATOMIC_ACQUIRE))
		(void)virt_device_irq_set(uart->dev,level);
}

void virt_uart_init(virt_uart*uart,const virt_uart_ops*ops,
	const virt_uart_options*options,const virt_uart_backend*backend){
	uart->ops=ops;
	uart->options=*options;
	uart->backend=*backend;
	spinlock_init(&uart->lock);
	uart->last_rx_ns=timer_read_milliseconds()*UINT64_C(1000000);
	uart->rx_limit=uart->tx_limit=VIRT_UART_FIFO;
	INIT_DELAYED_WORK(&uart->work,uart_work);
}

void virt_uart_reset(virt_uart*uart){
	if(!uart)return;
	cancel_delayed_work_sync(&uart->work);
	spinlock_lock(&uart->lock);
	uart->rx_head=uart->rx_count=0;
	virt_uart_tx_clear_locked(uart);
	uart->rx_enabled=uart->tx_enabled=false;
	uart->rx_timeout_latched=false;
	uart->rx_eof=false;
	uart->failed=false;
	uart->error=0;
	uart->last_rx_ns=timer_read_milliseconds()*UINT64_C(1000000);
	if(uart->ops->reset)uart->ops->reset(uart);
	spinlock_unlock(&uart->lock);
	virt_uart_update_irq(uart);
}

void virt_uart_quiesce(virt_uart*uart){
	if(!uart)return;
	spinlock_lock(&uart->lock);
	uart->stopping=true;
	uart->rx_enabled=uart->tx_enabled=false;
	spinlock_unlock(&uart->lock);
	cancel_delayed_work_sync(&uart->work);
	spinlock_lock(&uart->lock);
	uart->stopped=true;
	spinlock_unlock(&uart->lock);
	virt_uart_update_irq(uart);
}

void virt_uart_destroy(virt_uart*uart){
	if(!uart)return;
	virt_uart_quiesce(uart);
	virt_uart_put_backend(&uart->backend);
	free(uart);
}
