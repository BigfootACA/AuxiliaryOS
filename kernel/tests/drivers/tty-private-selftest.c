/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Reserved tty names and private tty ports (docs/design/uart-gamepad-mcu.md
 * section 4.5): a host keeps one name whichever path registers it, and a
 * private port is created at its mode and never enters the generic tty paths.
 */

#define TAG "tty-private-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static int fake_putc(device*dev,bool nonblock,uint8_t c){(void)dev;(void)nonblock;(void)c;return 0;}
static int fake_getc(device*dev,bool nonblock,uint8_t*c){(void)dev;(void)nonblock;(void)c;return EAGAIN;}

/* A host driver of its own tty class, and the private bridge's driver. */
static serial_driver host_driver={
	.driver={.id="tty-private-host",.name="tty private test host",.type=DRIVER_SERIAL},
	.tty={.name_prefix="ttyPRV",.major=250,.minor=0,.index=0,.count=1},
	.putc=fake_putc,.getc=fake_getc,
};
static serial_driver bridge_driver={
	.driver={.id="tty-private-bridge",.name="tty private test bridge",.type=DRIVER_SERIAL},
	.tty={.name_prefix="ttyBRG",.major=249,.minor=0,.index=0,.count=1},
	.putc=fake_putc,.getc=fake_getc,
};

static device host_a,host_b,host_c,bridge,plain;

/* A UART probed after the population that falls back from serdev in its probe, as GENI does. */
static int late_probe(device*dev){
	unsigned index;
	dev->features.tty_restricted=true;
	return tty_reserve_index(dev,&index);
}
static serial_driver late_driver={
	.driver={.id="tty-private-late",.name="tty private test late host",.type=DRIVER_SERIAL,.probe=late_probe},
	.tty={.name_prefix="ttyLTE",.major=247,.minor=0,.index=0,.count=1},
	.putc=fake_putc,.getc=fake_getc,
};

static void make(device*dev,const char*id,serial_driver*drv,bool private_tty){
	memset(dev,0,sizeof(*dev));
	strlcpy(dev->id,id,sizeof(dev->id));
	dev->driver=&drv->driver;
	dev->status=DEVICE_STARTED;
	dev->features.private_tty=private_tty;
	spinlock_init(&dev->lock);
	spinlock_init(&dev->tx_lock);
}

/* The mode of a devfs node, or -1 when it does not exist. */
static int node_mode(const char*name){
	char path[64];
	file*fo=NULL;
	snprintf(path,sizeof(path),"/dev/%s",name);
	if(file_open(NULL,&fo,path,FILE_READ)||!fo)return -1;
	int mode=(int)(fo->mode&0777);
	file_close(fo);
	return mode;
}

static int run_tests(void){
	unsigned a=0,a2=0,b=0,c=0;
	char name[32];
	passed=failed=0;
	make(&host_a,"tty-private-host-a",&host_driver,false);
	make(&host_b,"tty-private-host-b",&host_driver,false);
	make(&host_c,"tty-private-host-c",&host_driver,false);
	make(&bridge,"tty-private-bridge",&bridge_driver,true);
	make(&plain,"tty-private-plain",&bridge_driver,false);

	/* A reservation is the host's own, on every call. */
	check(!tty_reserve_index(&host_a,&a)&&!tty_reserve_index(&host_a,&a2)&&a==a2,
		"a host's reserved index is the same on every call");
	check(!tty_reserve_index(&host_b,&b)&&!tty_reserve_index(&host_c,&c)&&b!=a&&c!=b&&c!=a,
		"hosts of one class reserve distinct indexes");
	unsigned seen=0;
	check(!tty_reserved_index(&host_a,&seen)&&seen==a,"tty_reserved_index() returns the reservation");
	check(tty_reserved_index(&plain,&seen)==ENOENT,"a device without a reservation has none");

	/* A private port is named after its host and created at its mode. */
	check(!tty_register_private_port(&bridge,&host_a,0600),"register a private port for host A");
	snprintf(name,sizeof(name),"ttyPRV%u",a);
	check(node_mode(name)==0600,"the private node exists at mode 0600 from its creation");
	check(tty_populate_backend(&bridge)==ENODEV,"the private device never enters tty population");
	check(tty_register_private_port(&plain,&host_c,0600)==EINVAL,"a device not marked private gets no private port");

	/* A failed or removed attempt never consumes the name: a new one gets the same. */
	/* Opening the node started its receiver, which winds down after the close. */
	int removed;
	selftest_wait_while((removed=tty_unregister_backend(&bridge))==EBUSY)task_msleep(2);
	check(!removed,"remove the private port");
	check(node_mode(name)<0,"the private node is gone");
	check(!tty_register_private_port(&bridge,&host_a,0600)&&node_mode(name)==0600,
		"registering again reuses the reserved name");
	(void)tty_unregister_backend(&bridge);

	/* The host's own tty takes its reservation, not the class's next index. */
	check(!tty_populate_backend(&host_b),"populate host B's own tty");
	snprintf(name,sizeof(name),"ttyPRV%u",b);
	check(node_mode(name)==0660,"host B's own tty uses its reserved name at the generic mode");
	(void)tty_unregister_backend(&host_b);

	/* A UART that fell back from serdev keeps its own tty, root's only. */
	host_c.features.tty_restricted=true;
	check(!tty_populate_backend(&host_c),"populate a restricted host's own tty");
	snprintf(name,sizeof(name),"ttyPRV%u",c);
	check(node_mode(name)==0600,"a restricted host's own tty is created at 0600 under its reserved name");
	int gone;
	selftest_wait_while((gone=tty_unregister_backend(&host_c))==EBUSY)task_msleep(2);
	(void)gone;

	/* After the population, the probe's end registers a restricted UART's own tty. */
	device*late=device_create_by_driver(&late_driver.driver);
	if(check(late!=NULL,"create a UART probed after the population")){
		unsigned l=0;
		strlcpy(late->id,"tty-private-late",sizeof(late->id));
		check(tty_is_initialized()&&!device_register(drv_system,late)&&!driver_call_probe(late),
			"probe it after the population");
		check(!tty_reserved_index(late,&l),"its probe reserved its name");
		snprintf(name,sizeof(name),"ttyLTE%u",l);
		check(node_mode(name)==0600,"a restricted UART probed late gets its own tty at 0600 from the probe");
		int removed_late;
		selftest_wait_while((removed_late=device_unregister(late))==EBUSY)
			task_msleep(2);
		check(!removed_late&&node_mode(name)<0,"its tty goes with it");
	}

	log_info("tty private self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(tty_private,"tty-private","reserved tty names and private ports",run_tests,SELFTEST_DEFAULT);
