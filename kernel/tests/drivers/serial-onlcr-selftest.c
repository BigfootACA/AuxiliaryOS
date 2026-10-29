/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "serial-onlcr-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/tty/serial.h>

typedef struct serial_onlcr_backend{
	uint8_t output[512];
	size_t length;
	bool saw_onlcr;
}serial_onlcr_backend;

static void serial_onlcr_store(serial_onlcr_backend*backend,uint8_t byte){
	if(backend->length<sizeof(backend->output))
		backend->output[backend->length++]=byte;
}

static ssize_t serial_onlcr_write(
	device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags
){
	serial_onlcr_backend*backend=dev->data;
	size_t copied;
	(void)nonblock;
	if(has_bit(flags,SERIAL_WRITE_ONLCR))backend->saw_onlcr=true;
	copied=MIN(length,sizeof(backend->output)-backend->length);
	memcpy(backend->output+backend->length,data,copied);
	backend->length+=copied;
	return (ssize_t)length;
}

static int serial_onlcr_putc(device*dev,bool nonblock,uint8_t byte){
	serial_onlcr_backend*backend=dev->data;
	(void)nonblock;
	serial_onlcr_store(backend,byte);
	return 1;
}

static const serial_driver serial_onlcr_write_driver={
	.driver={
		.id="serial-onlcr-write-model",
		.name="Serial CRLF write model",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(serial_onlcr_backend),
	},
	.write=serial_onlcr_write,
};

static const serial_driver serial_onlcr_putc_driver={
	.driver={
		.id="serial-onlcr-putc-model",
		.name="Serial CRLF putc model",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(serial_onlcr_backend),
	},
	.putc=serial_onlcr_putc,
};

static bool serial_onlcr_expect(
	serial_onlcr_backend*backend,const void*expected,size_t length
){
	return backend->length==length&&!memcmp(backend->output,expected,length);
}

static void serial_onlcr_reset(serial_onlcr_backend*backend){
	backend->length=0;
	backend->saw_onlcr=false;
}

static void serial_onlcr_run(const serial_driver*driver,unsigned*passed,unsigned*failed){
	static const uint8_t already_crlf[]="kernel log line\r\n";
	static const uint8_t bare_lf[]="kernel log line\n";
	static const uint8_t expanded[]=
		"kernel log line\r\n";
	static const uint8_t repeated[]=
		"one\r\n\r\ntwo\r\nthree\r\n";
	static const uint8_t raw_lf[]="raw\n";
	device*dev=device_create_by_driver(&driver->driver);
	serial_onlcr_backend*backend=dev?dev->data:NULL;
	if(!dev||!backend){
		(*failed)++;
		log_error("FAIL: allocate serial CRLF model for %s",driver->driver.name);
		return;
	}
	strlcpy(dev->id,driver->driver.id,sizeof(dev->id));
	__atomic_store_n(&dev->status,DEVICE_STARTED,__ATOMIC_RELEASE);
#define check(_condition,_message) do{ \
	if(_condition)(*passed)++; \
	else{(*failed)++;log_error("FAIL: %s: %s",driver->driver.name,(_message));} \
}while(0)
	check(
		serial_print(dev,(const char*)already_crlf)==sizeof(already_crlf)-1&&
		serial_onlcr_expect(backend,already_crlf,sizeof(already_crlf)-1),
		"a complete kernel log line stays CRLF"
	);
	serial_onlcr_reset(backend);
	check(
		serial_print(dev,(const char*)bare_lf)==sizeof(bare_lf)-1&&
		serial_onlcr_expect(backend,expanded,sizeof(expanded)-1),
		"a kernel log line ending in LF is expanded"
	);
	serial_onlcr_reset(backend);
	check(
		serial_print(dev,"one\n\ntwo\r\nthree\n")==16&&
		serial_onlcr_expect(backend,repeated,sizeof(repeated)-1),
		"consecutive and existing CRLF sequences are preserved"
	);
	serial_onlcr_reset(backend);
	check(
		serial_call_write_flags(
			dev,false,(uint8_t*)raw_lf,sizeof(raw_lf)-1,0
		)==4&&serial_onlcr_expect(backend,raw_lf,sizeof(raw_lf)-1),
		"raw tty writes remain byte-exact"
	);
	check(!backend->saw_onlcr,"the serial core owns ONLCR expansion");
#undef check
	device_mem_free_all(dev);
	free(dev);
}

static int serial_onlcr_selftest(void){
	unsigned passed=0,failed=0;
	serial_onlcr_run(&serial_onlcr_write_driver,&passed,&failed);
	serial_onlcr_run(&serial_onlcr_putc_driver,&passed,&failed);
	log_info(
		"serial CRLF self test: %u passed, %u failed",passed,failed
	);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	serial_onlcr,"serial-onlcr","Serial console CRLF model",
	serial_onlcr_selftest,SELFTEST_DEFAULT
);
