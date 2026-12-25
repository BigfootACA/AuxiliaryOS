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

/* A receive wait that takes a while to return once cancelled, as one whose transfer is being stopped. */
static bool slow_waiting,slow_cancelled;
static int slow_getc(device*dev,bool nonblock,uint8_t*c){(void)dev;(void)nonblock;(void)c;return -EAGAIN;}
static int slow_rx_wait(device*dev,bool nonblock){
	(void)dev;(void)nonblock;
	__atomic_store_n(&slow_waiting,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&slow_cancelled,__ATOMIC_ACQUIRE))task_msleep(1);
	task_msleep(100);
	return ENODEV;
}
static void slow_rx_cancel(device*dev){(void)dev;__atomic_store_n(&slow_cancelled,true,__ATOMIC_RELEASE);}
static serial_driver slow_driver={
	.driver={.id="tty-private-slow",.name="tty test slow receiver",.type=DRIVER_SERIAL},
	.tty={.name_prefix="ttySLW",.major=246,.minor=0,.index=0,.count=1},
	.putc=fake_putc,.getc=slow_getc,.rx_event_wait=slow_rx_wait,.rx_event_cancel=slow_rx_cancel,
};

static device host_a,host_b,host_c,bridge,plain,slow;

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

/* A removal right after the node was used: the receiver is still inside the backend. */
static void removal_waits_for_receiver(void){
	unsigned index=0;
	char path[64];
	file*fo=NULL;
	make(&slow,"tty-private-slow",&slow_driver,false);
	slow_waiting=slow_cancelled=false;
	if(!check(!tty_reserve_index(&slow,&index)&&!tty_populate_backend(&slow),"populate a UART with a slow receiver"))return;
	snprintf(path,sizeof(path),"/dev/ttySLW%u",index);
	if(!check(!file_open(NULL,&fo,path,FILE_READ|FILE_WRITE)&&fo,"open it, which starts its receiver")){
		(void)tty_unregister_backend(&slow);
		return;
	}
	file_close(fo);
	for(unsigned i=0;i<1000U&&!__atomic_load_n(&slow_waiting,__ATOMIC_ACQUIRE);i++)task_msleep(1);
	int r=tty_unregister_backend(&slow);
	check(slow_waiting&&!r,"removal waits for the receiver to leave the backend");
	for(unsigned i=0;r==EBUSY&&i<1000U;i++){
		task_msleep(1);
		r=tty_unregister_backend(&slow);
	}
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

	removal_waits_for_receiver();

	log_info("tty private self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(tty_private,"tty-private","reserved tty names and private ports",run_tests,SELFTEST_DEFAULT);
