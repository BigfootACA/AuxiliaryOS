/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * In memory RAMOOPS serial
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/tty/serial.h>
#include<platform.h>
#include"ramoops-internal.h"

struct ramoops_port{
	struct ramoops_buffer*buf;
	size_t capacity;
	uint32_t mem_type;
	uint32_t flags;
	void*mapping;
	size_t mapping_size;
	spinlock lock;
	struct ramoops_port*trace_next;
};

static spinlock ramoops_trace_lock=spinlock_initiator;
static struct ramoops_port*ramoops_trace_port;
#ifdef CONFIG_FULL_SELFTEST
static struct ramoops_port ramoops_test_port={.lock=spinlock_initiator};
static unsigned ramoops_test_write_successes;

void ramoops_test_begin(struct ramoops_buffer*buffer,size_t capacity){
	uintn_t flags=spinlock_lock_irqsave(&ramoops_trace_lock);
	ramoops_test_write_successes=0;
	ramoops_test_port.buf=buffer,ramoops_test_port.capacity=capacity;
	ramoops_test_port.trace_next=ramoops_trace_port,ramoops_trace_port=&ramoops_test_port;
	spinlock_unlock_irqrestore(&ramoops_trace_lock,flags);
}

unsigned ramoops_test_end(void){
	uintn_t flags=spinlock_lock_irqsave(&ramoops_trace_lock);
	unsigned successes=ramoops_test_write_successes;
	ramoops_trace_port=ramoops_test_port.trace_next;
	ramoops_test_port.buf=NULL,ramoops_test_port.trace_next=NULL;
	spinlock_unlock_irqrestore(&ramoops_trace_lock,flags);
	return successes;
}
#endif

static void ramoops_trace_add(struct ramoops_port*port){
	uintn_t flags=spinlock_lock_irqsave(&ramoops_trace_lock);
	struct ramoops_port**at=&ramoops_trace_port;
	while(*at&&*at!=port)at=&(*at)->trace_next;
	if(!*at)*at=port;
	spinlock_unlock_irqrestore(&ramoops_trace_lock,flags);
}

static size_t ramoops_round_size(uint32_t value){
	if(!value)return 0;
	return (size_t)U(1)<<(31U-(unsigned)__builtin_clz(value));
}

static int ramoops_read_size(device*dev,const char*name,size_t*value){
	uint32_t raw;
	int r;
	if(unlikely(!dev||!name||!value))return EINVAL;
	*value=0;
	if((r=of_read_u32(&dev->of,name,&raw))!=0)return r==-FDT_ERR_NOTFOUND?0:EINVAL;
	*value=ramoops_round_size(raw);
	if(*value!=raw)dev_warn(dev,"rounding %s from 0x%"FMT_H32" to 0x%"FMT_HN,name,raw,(uintn_t)*value);
	return 0;
}

static bool ramoops_legacy_layout(device*dev){
	fdt tree=of_node_get_fdt(&dev->of);
	const char*name;
	int parent,length;
	if(!tree||(parent=fdt_parent_offset(tree,dev->of.node))<0)return false;
	name=fdt_get_name(tree,parent,&length);
	return !name||strcmp(name,"reserved-memory")!=0;
}

int ramoops_console_layout(device*dev,size_t total,size_t*offset,size_t*zone_size){
	size_t record,console,ftrace,pmsg,dump,count,size;
	uint32_t ecc=0;
	int r;
	if(unlikely(!dev||!total))return EINVAL;
	CHKRET(ramoops_read_size(dev,"record-size",&record));
	CHKRET(ramoops_read_size(dev,"console-size",&console));
	CHKRET(ramoops_read_size(dev,"ftrace-size",&ftrace));
	CHKRET(ramoops_read_size(dev,"pmsg-size",&pmsg));
	if((r=of_read_u32(&dev->of,"ecc-size",&ecc))!=0&&r!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(ecc)return ENOTSUP;
	if(ramoops_legacy_layout(dev)&&record&&!console&&!ftrace&&!pmsg)
		console=record,pmsg=record;
	/* This backend has no pmsg reader, so use a pmsg-only region for console. */
	if(!console&&!record&&!ftrace&&pmsg)console=pmsg,pmsg=0;
	if(unlikely(console>total||ftrace>total-console||pmsg>total-console-ftrace))return ENOSPC;
	dump=total-console-ftrace-pmsg;
	*offset=0;
	if(record){
		if(unlikely(!(count=dump/record)))return ENOSPC;
		size=(dump/count)&~(size_t)1;
		if(unlikely(!size||count>SIZE_MAX/size))return EOVERFLOW;
		*offset=count*size;
	}
	if(unlikely(!console||console<=sizeof(struct ramoops_buffer)))return ENODEV;
	if(unlikely(*offset>total-console))return ENOSPC;
	*zone_size=console;
	return 0;
}

static void ramoops_reset_buffer(struct ramoops_port*port){
	port->buf->sig=RAMOOPS_SIG;
	__atomic_store_n(&port->buf->size,0,__ATOMIC_RELEASE);
	__atomic_store_n(&port->buf->start,0,__ATOMIC_RELEASE);
}

static bool ramoops_buffer_valid(struct ramoops_port*port){
	uint32_t start,size;
	if(port->buf->sig!=RAMOOPS_SIG)return false;
	start=__atomic_load_n(&port->buf->start,__ATOMIC_ACQUIRE);
	size=__atomic_load_n(&port->buf->size,__ATOMIC_ACQUIRE);
	return size<=port->capacity&&start<=size&&start<port->capacity;
}

/*
 * The buffer survives a reboot, so its content belongs to the previous
 * boot until this one starts logging. Print the tail before the first
 * write, from a copy: logging would overwrite the bytes being printed.
 */
#define RAMOOPS_REPLAY_BYTES 4096U
#define RAMOOPS_REPLAY_LINE 200U
#define RAMOOPS_REPLAY_TEXT (RAMOOPS_REPLAY_LINE*4U+16U)

size_t ramoops_replay_format(
	const uint8_t*line,size_t length,char*text,size_t capacity
){
	static const char hex[]="0123456789ABCDEF";
	static const char marker[]="...[truncated]";
	size_t input=0,output=0,limit=MIN(length,RAMOOPS_REPLAY_LINE);
	size_t marker_size=sizeof(marker)-1U;
	bool truncated=length>limit;
	if(!line||!text||capacity<2U)return 0;
	while(input<limit){
		uint8_t ch=line[input];
		size_t needed=(ch>=0x20U&&ch<=0x7eU&&ch!='\\')?1U:4U;
		if(output+needed+(truncated?marker_size:0U)>=capacity)break;
		if(needed==1U)text[output++]=(char)ch;
		else{
			text[output++]='\\',text[output++]='x';
			text[output++]=hex[ch>>4],text[output++]=hex[ch&0xfU];
		}
		input++;
	}
	if(input<length)truncated=true;
	if(truncated){
		if(marker_size<capacity){
			if(output+marker_size>=capacity)
				output=capacity-marker_size-1U;
			memcpy(text+output,marker,marker_size),output+=marker_size;
		}else{
			output=0,text[output++]='~';
		}
	}
	text[output]=0;
	return output;
}

static void ramoops_replay_previous(struct ramoops_port*port){
	uint32_t start,size;
	size_t capacity,total,begin,printed=0;
	char text[RAMOOPS_REPLAY_TEXT],*saved,*line,*end;
	if(!port||!port->buf||!ramoops_buffer_valid(port))return;
	capacity=port->capacity;
	start=__atomic_load_n(&port->buf->start,__ATOMIC_ACQUIRE);
	size=__atomic_load_n(&port->buf->size,__ATOMIC_ACQUIRE);
	if(!size)return;
	total=size>RAMOOPS_REPLAY_BYTES?RAMOOPS_REPLAY_BYTES:size;
	if(!total||!(saved=zalloc(total+1U)))return;
	begin=((size_t)start+capacity-total)%capacity;
	for(size_t i=0;i<total;i++)saved[i]=(char)port->buf->data[(begin+i)%capacity];
	log_info("ramoops: replaying %zu bytes of the previous boot",total);
	line=saved;
	end=saved+total;
	while(line<end&&printed<64U){
		size_t span;
		char*split=memchr(line,'\n',(size_t)(end-line));
		span=split?(size_t)(split-line):(size_t)(end-line);
		if(span){
			(void)ramoops_replay_format((const uint8_t*)line,span,text,sizeof(text));
			log_debug("prev: %s",text);
		}
		printed++;
		line=split?split+1:end;
	}
	free(saved);
}

void ramoops_buffer_write(struct ramoops_buffer*buffer,size_t capacity,const char*text,size_t length){
	uint32_t start=buffer->start,size=buffer->size;
	for(size_t i=0;i<length;i++){
		buffer->data[start]=(uint8_t)text[i];
		if(++start==capacity)start=0;
		if(size<capacity)size++;
	}
	__atomic_store_n(&buffer->size,size,__ATOMIC_RELEASE);
	__atomic_store_n(&buffer->start,start,__ATOMIC_RELEASE);
	mem_barrier();
}

bool ramoops_write_atomic(const char*str,size_t len){
	struct ramoops_port*port;
	bool written=false;
	uintn_t flags;
	if(!str||!len||len>256U)return false;
	flags=irq_save();
	if(spinlock_trylock(&ramoops_trace_lock)!=0){
		irq_restore(flags);
		return false;
	}
	port=ramoops_trace_port;
	if(!port||!port->buf||spinlock_trylock(&port->lock)!=0)goto out;
	if(!ramoops_buffer_valid(port))ramoops_reset_buffer(port);
	ramoops_buffer_write(port->buf,port->capacity,str,len);
	spinlock_unlock(&port->lock);
	written=true;
#ifdef CONFIG_FULL_SELFTEST
	if(port==&ramoops_test_port)ramoops_test_write_successes++;
#endif
	out:
	spinlock_unlock(&ramoops_trace_lock);
	irq_restore(flags);
	return written;
}

static int ramoops_putc(device*dev,bool nonblock,uint8_t c){
	struct ramoops_port*port;
	uintn_t irq_flags;
	if(unlikely(!dev||!(port=dev->data)||!port->buf))RET(EINVAL);
	(void)nonblock;
	irq_flags=spinlock_lock_irqsave(&port->lock);
	if(unlikely(!ramoops_buffer_valid(port)))ramoops_reset_buffer(port);
	ramoops_buffer_write(port->buf,port->capacity,(const char*)&c,1);
	spinlock_unlock_irqrestore(&port->lock,irq_flags);
	errno=0;
	return 1;
}

int ramoops_resolve_region(device*dev,uint64_t*physical,uint64_t*total){
	of_phandle_args region;
	fdt tree;
	int node,r;
	if(!dev||!physical||!total)return EINVAL;
	tree=of_node_get_fdt(&dev->of);
	node=dev->of.node;
	if(of_is_compatible(&dev->of,"qcom,ramoops")){
		if((r=of_parse_phandle_with_fixed_args(&dev->of,"memory-region",0,0,&region)))return r;
		if((r=of_reserved_memory_claim(&region.node)))return r;
		tree=of_node_get_fdt(&region.node);
		node=region.node.node;
	}
	if(tree&&fdt_parent_offset(tree,node)==fdt_path_offset(tree,"/reserved-memory")){
		/* a ramoops node in /reserved-memory is its own pool */
		if(node==dev->of.node&&(r=of_reserved_memory_claim(&dev->of)))return r;
		if(fdt_get_reserved_reg(tree,node,0,physical,total)){
			if(fdt_get_reserved_alloc(tree,node,0,NULL,NULL,NULL,NULL))return EPROBE_DEFER;
			return ENODEV;
		}
		if(!*total||fdt_get_reserved_reg(tree,node,1,NULL,NULL)!=-FDT_ERR_NOTFOUND)return EINVAL;
		return 0;
	}
	if((r=of_address_to_resource(&dev->of,0,physical,total)))return r;
	return of_get_reg(&dev->of,1,NULL,NULL)?ERANGE:0;
}

static int ramoops_probe(device*dev){
	struct ramoops_port*port;
	struct ramoops_mapping mapping;
	uint64_t physical,total;
	uintn_t aligned;
	size_t memory_offset,mapping_size,span,offset=0,zone_size=0;
	uint32_t value;
	int r;
	bool downstream;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	downstream=of_is_compatible(&dev->of,"qcom,ramoops");
	CHKRET(ramoops_resolve_region(dev,&physical,&total));
	if(unlikely(physical>UINTN_MAX||total>SIZE_MAX||total<PAGE_SIZE))return ERANGE;
	CHKRET(ramoops_console_layout(dev,(size_t)total,&offset,&zone_size));
	port->mem_type=downstream?2U:fdt_getprop(of_node_get_fdt(&dev->of),dev->of.node,"unbuffered",NULL)?1U:0U;
	if((r=of_read_u32(&dev->of,"mem-type",&value))==0)port->mem_type=value;
	else if(r!=-FDT_ERR_NOTFOUND)return EINVAL;
	if((r=of_read_u32(&dev->of,"flags",&port->flags))!=0&&r!=-FDT_ERR_NOTFOUND)return EINVAL;
	CHKRET(ramoops_mapping_for_type(port->mem_type,&mapping));
	aligned=round_down((uintn_t)physical,PAGE_SIZE);
	memory_offset=(size_t)((uintn_t)physical-aligned);
	if(unlikely((size_t)total>SIZE_MAX-memory_offset))return EOVERFLOW;
	span=memory_offset+(size_t)total;
	if(unlikely(span>SIZE_MAX-(PAGE_SIZE-1U)))return EOVERFLOW;
	mapping_size=round_up(span,PAGE_SIZE);
	port->mapping=vmap_phys(aligned,mapping_size,mapping.type,mapping.flags);
	if(!port->mapping)return errno?:ENOMEM;
	port->mapping_size=mapping_size;
	port->buf=(void*)((uintptr_t)port->mapping+memory_offset+offset);
	port->capacity=zone_size-sizeof(*port->buf);
	spinlock_init(&port->lock);
	if(!ramoops_buffer_valid(port))ramoops_reset_buffer(port);
	ramoops_replay_previous(port);
	ramoops_trace_add(port);
	dev_info(
		dev,"RAM Oops console 0x%"FMT_HN" bytes at 0x%"FMT_H64" (0x%"FMT_HN"), mem-type %"FMT_U32,
		(uintn_t)zone_size,physical+offset,(uintn_t)port->buf,port->mem_type
	);
	RET(0);
}

static int ramoops_remove(device*dev){
	struct ramoops_port*port;
	int r;
	if(unlikely(!dev||!(port=dev->data)))return EINVAL;
	if((r=serial_logger_unregister(dev))!=0&&r!=ENOENT)return r;
	uintn_t trace_flags=spinlock_lock_irqsave(&ramoops_trace_lock);
	struct ramoops_port**at=&ramoops_trace_port;
	while(*at&&*at!=port)at=&(*at)->trace_next;
	if(*at)*at=port->trace_next;
	port->trace_next=NULL;
	port->buf=NULL;
	port->capacity=0;
	spinlock_unlock_irqrestore(&ramoops_trace_lock,trace_flags);
	if(port->mapping)vfree(port->mapping);
	port->mapping=NULL;
	port->mapping_size=0;
	return 0;
}

static of_match ramoops_of_match[]={
	{"ramoops",NULL},
	{"qcom,ramoops",NULL},
	{NULL,NULL},
};

static serial_driver ramoops={
	.driver = {
		.id        = "ramoops",
		.name      = "RAM Oops serial",
		.type      = DRIVER_SERIAL,
		.probe     = ramoops_probe,
		.remove    = ramoops_remove,
		.data_size = sizeof(struct ramoops_port),
		.of        = ramoops_of_match,
		.features  = {
			.early = true,
			.console = true,
			.logger = true,
		},
	},
	.putc = ramoops_putc,
};

REGISTER_DRIVER(ramoops);
