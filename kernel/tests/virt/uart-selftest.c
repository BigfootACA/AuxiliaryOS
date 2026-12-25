/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The PL011 model as a guest and as a backend see it: reset values,
 * byte streaming, FIFO thresholds, loopback and bounded stopping. */

#define TAG "virt-uart-test"
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/virt/bus.h>
#include<kernel/virt/device.h>
#include<kernel/ipc/ipcbus.h>
#include "../../ipc/ipcbus/ipcbus-private.h"
#include "../../virt/devices/serial-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/fs/pipe.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<aux/ipcbus-virt.h>
#include<errno.h>
#include<poll.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define UART_BASE 0x09000000ULL
#define UART_RAM_BASE 0x40000000ULL
#define UART_RAM_SIZE (2ULL<<20)
#define UART_SPI 32U

#define PL011_DR 0x000U
#define PL011_RSR 0x004U
#define PL011_FR 0x018U
#define PL011_IBRD 0x024U
#define PL011_FBRD 0x028U
#define PL011_LCR_H 0x02cU
#define PL011_CR 0x030U
#define PL011_IFLS 0x034U
#define PL011_IMSC 0x038U
#define PL011_RIS 0x03cU
#define PL011_MIS 0x040U
#define PL011_ICR 0x044U

static unsigned passed,failed;
static uint64_t request_words[128];
static uint64_t reply_words[256];
static size_t last_reply_len;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

typedef struct uartvm{
	ipcbus_kconn*conn;
	char path[48];
	file*cap;
	file*in_read,*in_write;
	file*out_read,*out_write;
}uartvm;

static int call_files(uartvm*v,const char*name,
	int(*extra)(ipcbus_writer*),file*const*files,size_t nfiles){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0,r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	if(extra&&(r=extra(&w))){
		ipcbus_writer_fini(&w);
		return r;
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(v->conn,v->path,name,data,len,files,nfiles,
		reply_words,sizeof(reply_words),&last_reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status;
}

static int call_cap(uartvm*v,const char*name,int(*extra)(ipcbus_writer*)){
	file*own[1]={v->cap};
	return call_files(v,name,extra,own,1);
}

static bool setup(uartvm*v,const char*name){
	ipcbus_writer w;
	const void*data;
	const char*path;
	size_t len;
	int status=0;
	memset(v,0,sizeof(*v));
	if(ipcbus_kconn_create(64*1024,&v->conn))return false;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,name);
	ipcbus_write_key(&w,"platform-generation");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	if(ipcbus_writer_finish(&w,&data,&len))return false;
	if((status=selftest_wait_call(v->conn,VIRT_BUS_ROOT,"Create",data,len,
		reply_words,sizeof(reply_words),&last_reply_len,&status,0))||status){
		ipcbus_writer_fini(&w);
		return false;
	}
	ipcbus_writer_fini(&w);
	if(!(path=ipcbus_view_string(ipcbus_view_get(
		ipcbus_view_root(reply_words,last_reply_len,NULL),"path"),NULL)))
		return false;
	strlcpy(v->path,path,sizeof(v->path));
	if(!(v->cap=virt_bus_test_capability(v->path)))return false;
	{
		file*own[1]={v->cap};
		ipcbus_writer_init(&w,request_words,sizeof(request_words));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
		ipcbus_write_key(&w,"cpus");ipcbus_write_int(&w,1);
		ipcbus_write_key(&w,"memory-model");ipcbus_write_string(&w,"host");
		ipcbus_write_key(&w,"ram-base");ipcbus_write_int(&w,UART_RAM_BASE);
		ipcbus_write_key(&w,"ram-size");ipcbus_write_int(&w,UART_RAM_SIZE);
		ipcbus_write_key(&w,"shared-base");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"shared-size");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"ipa-bits");ipcbus_write_int(&w,40);
		ipcbus_write_map_end(&w);
		if(ipcbus_writer_finish(&w,&data,&len)||
			ipcbus_kconn_call_files(v->conn,v->path,"Configure",data,len,own,1,
				reply_words,sizeof(reply_words),&last_reply_len,&status,0)||status){
			ipcbus_writer_fini(&w);
			return false;
		}
		ipcbus_writer_fini(&w);
	}
	return call_cap(v,"MemoryAllocate",NULL)==0;
}

static void release(uartvm*v){
	if(v->in_read)file_unref(v->in_read);
	if(v->in_write)file_unref(v->in_write);
	if(v->out_read)file_unref(v->out_read);
	if(v->out_write)file_unref(v->out_write);
	if(v->cap)file_unref(v->cap);
	if(v->conn)ipcbus_kconn_destroy(v->conn);
	virt_bus_test_flush();
	memset(v,0,sizeof(*v));
}

static const char*uart_id="uart0";
static const char*uart_type="pl011";
static int extra_device(ipcbus_writer*w){
	ipcbus_write_key(w,"id");ipcbus_write_string(w,uart_id);
	ipcbus_write_key(w,"type");ipcbus_write_string(w,uart_type);
	ipcbus_write_key(w,"mmio-base");ipcbus_write_int(w,UART_BASE);
	ipcbus_write_key(w,"mmio-size");ipcbus_write_int(w,0x1000);
	ipcbus_write_key(w,"irq");ipcbus_write_int(w,UART_SPI);
	ipcbus_write_key(w,"irq-flags");ipcbus_write_int(w,4);
	ipcbus_write_key(w,"backend");
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"input");ipcbus_write_fd(w,1);
	ipcbus_write_key(w,"output");ipcbus_write_fd(w,2);
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"options");
	ipcbus_write_map_begin(w);ipcbus_write_map_end(w);
	return 0;
}

static int add_uart(uartvm*v){
	file*own[3]={v->cap,v->in_read,v->out_write};
	int r;
	if((r=call_files(v,"DeviceAdd",extra_device,own,3)))return r;
	if(ipcbus_view_type(ipcbus_view_get(ipcbus_view_root(reply_words,
		last_reply_len,NULL),"handle"))!=IPCBUS_TYPE_INTEGER)return EIO;
	return 0;
}

static int add_uart_kind(uartvm*v,const char*kind){
	int r;
	uart_type=kind;
	r=add_uart(v);
	uart_type="pl011";
	return r;
}

static int mmio(uartvm*v,uint32_t offset,unsigned width,bool write,
	uint32_t value,uint32_t*out){
	virt_mmio_access access={.address=UART_BASE+offset,.width=width,
		.write=write,.data=value};
	int r=virt_bus_test_device_dispatch(v->path,&access);
	if(!r&&out)*out=(uint32_t)access.data;
	return r;
}

static uint32_t read32(uartvm*v,uint32_t offset){
	uint32_t value=0;
	int r=mmio(v,offset,4,false,0,&value);
	if(r)log_error("PL011 read %#x failed: %d",offset,r);
	return value;
}

static uint32_t read_byte(uartvm*v,uint32_t offset){
	uint32_t value=0;
	int r=mmio(v,offset,1,false,0,&value);
	if(r)log_error("PL011 byte read %#x failed: %d",offset,r);
	return value;
}

static void write32(uartvm*v,uint32_t offset,uint32_t value){
	int r=mmio(v,offset,4,true,value,NULL);
	if(r)log_error("PL011 write %#x failed: %d",offset,r);
}

static void write_byte(uartvm*v,uint8_t value){
	int r=mmio(v,PL011_DR,1,true,value,NULL);
	if(r)log_error("PL011 DR write failed: %d",r);
}

static uint32_t ns_read(uartvm*v,unsigned offset,unsigned width){
	uint32_t value=0;
	int r=mmio(v,offset,width,false,0,&value);
	if(r)log_error("NS16550 read %#x failed: %d",offset,r);
	return value;
}

static void ns_write(uartvm*v,unsigned offset,unsigned width,uint32_t value){
	int r=mmio(v,offset,width,true,value,NULL);
	if(r)log_error("NS16550 write %#x failed: %d",offset,r);
}

static bool wait_bytes(file*fo,const void*want,size_t size){
	uint8_t got[64];
	size_t read=0;
	size_t have=0;
	selftest_wait_loop_state("UART file delivers the full expected payload",
		"have=%zu expected=%zu",have,size){
		uint32_t mask=file_poll(fo,NULL);
		if(mask&(POLLERR|POLLHUP|POLLNVAL))return false;
		if(mask&(POLLIN|POLLRDNORM)){
			if(file_read(fo,got+have,sizeof(got)-have,&read)||!read)return false;
			have+=read;
			if(have>=size)return have==size&&!memcmp(got,want,size);
		}
		task_msleep(2);
	}
}

static bool wait_rx(uartvm*v){
	selftest_wait_loop_state("PL011 RX FIFO becomes nonempty","flags=%#x",read32(v,PL011_FR)){
		if(!(read32(v,PL011_FR)&(1U<<4)))return true;
		task_msleep(2);
	}
}

static bool wait_rx_ns(uartvm*v){
	selftest_wait_loop_state("NS16550 RX data becomes ready","line_status=%#x",(unsigned)ns_read(v,5,1)){
		if(ns_read(v,5,1)&1U)return true;
		task_msleep(2);
	}
}

static unsigned fill_pipe(file*fo){
	uint8_t fill[128];
	size_t written;
	unsigned total=0;
	memset(fill,'f',sizeof(fill));
	while(total<4096){
		written=0;
		if(file_write(fo,fill,sizeof(fill),&written)||!written)break;
		total+=written;
	}
	return total;
}

static bool drain_pipe_burst(file*fo,unsigned filler,unsigned burst){
	uint8_t buf[128];
	unsigned fill=0,seen=0,total=0;
	selftest_wait_while(total<filler+burst){
		uint32_t mask=file_poll(fo,NULL);
		size_t got=0;
		if(mask&(POLLERR|POLLHUP|POLLNVAL))return false;
		if(!(mask&(POLLIN|POLLRDNORM))){
			task_msleep(2);
			continue;
		}
		if(file_read(fo,buf,sizeof(buf),&got)||!got)return false;
		for(size_t j=0;j<got;j++){
			total++;
			if(buf[j]=='f'){
				if(seen)return false;
				fill++;
			}else if(buf[j]=='x')
				seen++;
			else
				return false;
		}
	}
	return total==filler+burst&&fill==filler&&seen==burst;
}

static uartvm*empty_vm;
static uint32_t empty_offset,empty_width,empty_value;
static unsigned emptied;

/* The guest empties its FIFO, and puts a byte in, while the last ones are being written out. */
static void empty_fifo(void){
	if(emptied++)return;
	(void)mmio(empty_vm,empty_offset,empty_width,true,empty_value,NULL);
	(void)mmio(empty_vm,0,1,true,'n',NULL);
}

static void test_emptied(uartvm*v,uint32_t offset,uint32_t width,uint32_t value,const char*name){
	static const uint8_t want[]="abcn";
	empty_vm=v,empty_offset=offset,empty_width=width,empty_value=value,emptied=0;
	/* Three bytes at once: the host pipe is full until they are all in. */
	unsigned filler=fill_pipe(v->out_write);
	uint8_t got[128];
	size_t read=0;
	for(unsigned i=0;i<3;i++)(void)mmio(v,0,1,true,want[i],NULL);
	__atomic_store_n(&virt_uart_test_written,empty_fifo,__ATOMIC_RELEASE);
	while(filler){
		if(file_read(v->out_read,got,MIN(sizeof(got),(size_t)filler),&read)||!read)break;
		filler-=read;
	}
	check(!filler&&wait_bytes(v->out_read,want,sizeof(want)-1),name);
	__atomic_store_n(&virt_uart_test_written,NULL,__ATOMIC_RELEASE);
}

static void pl011_test(void){
	uartvm v;
	uint32_t value;
	static const uint8_t hello[]="hello";
	static const uint8_t input[]="in";
	if(!check(setup(&v,"pl011"),"set up a PL011 VM"))return;
	if(!check(!pipe_create(&v.in_read,&v.in_write,FILE_NONBLOCK),
		"create the host input pipe"))goto out;
	if(!check(!pipe_create(&v.out_read,&v.out_write,FILE_NONBLOCK),
		"create the host output pipe"))goto out;
	if(!check(!add_uart(&v),"add the PL011 device"))goto out;
	check(read32(&v,PL011_FR)==0x97,"PL011 reset flags are empty and asserted");
	check(read32(&v,PL011_CR)==0x300,"PL011 reset control is UARTEN clear");
	check(read32(&v,PL011_IFLS)==0x12,"PL011 reset FIFO select is one half");
	check(read32(&v,PL011_LCR_H)==0,"PL011 reset line control is zero");
	check(read32(&v,PL011_IBRD)==0&&read32(&v,PL011_FBRD)==0,
		"PL011 reset divisors are zero");
	check(read32(&v,0xfe0)==0x11&&read32(&v,0xfe4)==0x10&&
		read32(&v,0xfe8)==0x14&&read32(&v,0xfec)==0x00,
		"PL011 primary identification matches the ARM values");
	check(read32(&v,0xff0)==0x0d&&read32(&v,0xff4)==0xf0&&
		read32(&v,0xff8)==0x05&&read32(&v,0xffc)==0xb1,
		"PL011 component identification matches the ARM values");
	check(mmio(&v,PL011_DR,2,false,0,&value)==EINVAL,
		"PL011 refuses a halfword data access");
	check(mmio(&v,PL011_FR+1,4,false,0,&value)==EINVAL,
		"PL011 refuses a misaligned register");
	check(!mmio(&v,0x100,4,false,0,&value)&&value==0,
		"an undefined PL011 register reads zero");
	write32(&v,PL011_IBRD,13);
	write32(&v,PL011_FBRD,1);
	write32(&v,PL011_LCR_H,0x70);
	check(read32(&v,PL011_IBRD)==13&&read32(&v,PL011_FBRD)==1&&
		read32(&v,PL011_LCR_H)==0x70,"PL011 stores divider and format fields");
	write32(&v,PL011_CR,0x301);
	check(read32(&v,PL011_CR)==0x301,"PL011 enables the UART and transmitter");
	for(size_t i=0;i<sizeof(hello)-1;i++)write_byte(&v,hello[i]);
	check(wait_bytes(v.out_read,hello,sizeof(hello)-1),
		"guest bytes reach the host output stream");
	write32(&v,PL011_LCR_H,0xf0);
	write32(&v,PL011_CR,0x301);
	unsigned filler=fill_pipe(v.out_write);
	check(filler>0,"fill the host pipe so the transmit FIFO stalls");
	for(unsigned i=0;i<32;i++)write_byte(&v,'x');
	check((read32(&v,PL011_FR)&(1U<<5))!=0,
		"a full PL011 transmit FIFO reports TXFF");
	check(drain_pipe_burst(v.out_read,filler,16),
		"only the bounded transmit FIFO reaches the host");
	test_emptied(&v,PL011_LCR_H,4,0x60,"a PL011 FIFO emptied while it is written out loses nothing after that");
	write32(&v,PL011_LCR_H,0xf0);
	write32(&v,PL011_CR,0x381);
	write_byte(&v,'L');
	check(wait_rx(&v)&&read_byte(&v,PL011_DR)=='L',
		"PL011 loopback returns the transmitted byte");
	check(!file_write(v.in_write,input,sizeof(input)-1,NULL),
		"the host writes into its input stream");
	check(wait_rx(&v)&&read_byte(&v,PL011_DR)=='i'&&
		read_byte(&v,PL011_DR)=='n',"host bytes reach the guest receiver");
	write32(&v,PL011_IFLS,0x00);
	write32(&v,PL011_IMSC,(1U<<5)|(1U<<4));
	check((read32(&v,PL011_MIS)&(1U<<5))!=0,
		"an empty transmit FIFO raises the masked TX interrupt");
	check(!file_write(v.in_write,"TQ",2,NULL),
		"the host sends bytes for the receive interrupt");
	check(wait_rx(&v),"the receive byte arrives");
	selftest_wait_while(!(read32(&v,PL011_RIS)&(1U<<6)))task_msleep(1);
	value=read32(&v,PL011_RIS);
	check((value&(1U<<4))!=0,"PL011 asserts the receive interrupt level");
	check((value&(1U<<6))!=0,"PL011 latches the receive timeout");
	check(read_byte(&v,PL011_DR)=='T'&&read_byte(&v,PL011_DR)=='Q',
		"the bytes can still be read");
	write32(&v,PL011_ICR,1U<<6);
	value=read32(&v,PL011_RIS);
	check((value&(1U<<4))==0,"reading the byte clears the receive level");
	/* Overflow is the only error source without a physical line. */
	write32(&v,PL011_LCR_H,0x70|(1U<<4));
	for(unsigned i=0;i<32;i++)write_byte(&v,(uint8_t)i);
	value=read32(&v,PL011_RIS);
	check((value&(1U<<10))!=0,"a full receive FIFO latches overrun");
	check((read32(&v,PL011_RSR)&(1U<<3))!=0,
		"RSR reports the same overrun");
	write32(&v,PL011_ICR,1U<<10);
	check(!(read32(&v,PL011_RIS)&(1U<<10)),"ICR clears the overrun latch");
out:
	release(&v);
}

static void ns16550_test(void){
	uartvm v;
	static const uint8_t output[]="hi";
	if(!check(setup(&v,"ns16550"),"set up an NS16550A VM"))return;
	if(!check(!pipe_create(&v.in_read,&v.in_write,FILE_NONBLOCK),
		"create the NS16550A input pipe"))goto out;
	if(!check(!pipe_create(&v.out_read,&v.out_write,FILE_NONBLOCK),
		"create the NS16550A output pipe"))goto out;
	if(!check(!add_uart_kind(&v,"ns16550"),"add the NS16550A device"))goto out;
	check(ns_read(&v,5,1)==0x60,"NS16550A reset LSR is THRE and TEMT");
	check(ns_read(&v,6,1)==0xb0,"NS16550A reset MSR asserts modem inputs");
	check(ns_read(&v,2,1)==0x01,"NS16550A reset IIR has no pending source");
	check(ns_read(&v,1,1)==0&&ns_read(&v,3,1)==0&&ns_read(&v,4,1)==0,
		"NS16550A reset IER, LCR and MCR are zero");
	check(ns_read(&v,0,1)==0&&ns_read(&v,7,1)==0,
		"NS16550A reset data and scratch registers are zero");
	check(ns_read(&v,0x100,1)==0,"NS16550A holes read zero");
	check(mmio(&v,1,2,false,0,NULL)==EINVAL,
		"NS16550A refuses a halfword register access");
	ns_write(&v,3,1,0x80);
	ns_write(&v,0,1,13);
	check(ns_read(&v,0,1)==13,"NS16550A DLAB selects the divisor latch");
	ns_write(&v,3,1,0x03);
	ns_write(&v,1,1,0x03);
	ns_write(&v,2,1,0x07);
	ns_write(&v,4,1,0x0b);
	uint32_t iir=ns_read(&v,2,1);
	check((iir&0x0e)==0x02,
		"NS16550A IIR reports a pending THRE");
	check((ns_read(&v,2,1)&0x0e)==0x00,
		"reading THRE acknowledges it until the next empty transition");
	ns_write(&v,0,1,'h');
	ns_write(&v,0,1,'i');
	check(wait_bytes(v.out_read,output,sizeof(output)-1),
		"NS16550A transmit bytes reach the host stream");
	ns_write(&v,4,1,0x1b);
	ns_write(&v,0,1,'L');
	check(ns_read(&v,0,1)=='L',"NS16550A loopback returns a byte");
	check(ns_read(&v,6,1)==0xb0,"NS16550A loopback modem inputs match MCR");
	ns_write(&v,4,1,0x13);
	uint32_t msr=ns_read(&v,6,1);
	check(msr==0x38,"NS16550A latches modem input deltas");
	check(ns_read(&v,6,1)==0x30,"reading MSR clears its deltas");
	ns_write(&v,4,1,0x0b);
	check(!file_write(v.in_write,"Z",1,NULL),
		"the host writes an NS16550A input byte");
	check(wait_rx_ns(&v)&&ns_read(&v,0,1)=='Z',
		"NS16550A receives a host byte");
	ns_write(&v,2,1,0x41);
	check(!file_write(v.in_write,"T",1,NULL),
		"the host writes one byte below the receive threshold");
	uint32_t timeout_iir;
	selftest_wait_while(((timeout_iir=ns_read(&v,2,1))&0x0e)!=0x0c)task_msleep(1);
	check((timeout_iir&0x0e)==0x0c,
		"NS16550A raises the receive timeout source");
	check(ns_read(&v,0,1)=='T',"the timed-out byte is still readable");
	ns_write(&v,2,1,0x00);
	ns_write(&v,4,1,0x1b);
	ns_write(&v,0,1,1);
	ns_write(&v,0,1,2);
	check((ns_read(&v,5,1)&(1U<<1))!=0,
		"a full NS16550A receive FIFO latches overrun");
out:
	release(&v);
}

static int selftest(void){
	virt_bus_test_scope scope;
	int error,restore;
	virt_bus_test_scope_begin(&scope);
	error = ipcbus_namespace_prepare(VIRT_BUS_ROOT);
	if(error)goto out;
	pl011_test();
	ns16550_test();
out:
	virt_bus_test_flush();
	restore=virt_bus_test_scope_end(&scope);
	if(restore){
		check(false,"restore the virtual bus provider and namespace");
		error=restore;
	}
	if(error==ENODEV||error==ENOTSUP)return error;
	log_info("virt UART self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:error;
}

REGISTER_DRIVER_SELFTEST(virt_uart,"virt-uart",
	"PL011 and NS16550A register models and host streams",selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
