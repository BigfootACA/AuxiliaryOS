/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The serdev tty bridge (docs/design/uart-gamepad-mcu.md section 4.5): a UART
 * made for children that no driver uses after the final probe pass becomes a
 * private 0600 tty, its described children show "tty", and the UART can be
 * detached for a later driver.
 */

#define TAG "serdev-bridge-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/serdev.h>
#include<kernel/tty/tty.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include"../../tty/core/tty-private.h"

#define BLOB 4096
static unsigned passed,failed;
static uint8_t live[BLOB] __attribute__((aligned(8)));
static uint8_t desc[BLOB] __attribute__((aligned(8)));
static fdt live_handle=live;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* The UART: what the bridge writes lands here. */
static uint8_t written[16];
static size_t written_count;
static ssize_t fake_write(struct serdev_controller*c,const uint8_t*data,size_t count){
	(void)c;
	for(size_t i=0;i<count&&written_count<sizeof(written);i++)written[written_count++]=data[i];
	return (ssize_t)count;
}
static int fake_ok(struct serdev_controller*c){(void)c;return 0;}
/* The UART's close fails while close_failures lasts. */
static unsigned close_failures;
static int fake_close(struct serdev_controller*c){
	(void)c;
	if(close_failures){close_failures--;return EIO;}
	return 0;
}
static int fake_drain(struct serdev_controller*c,uint64_t timeout){(void)c;(void)timeout;return 0;}
static const struct serdev_controller_ops fake_ops={
	.write_buf=fake_write,.open=fake_ok,.close=fake_close,.wait_until_sent=fake_drain,
};

/* The UART host is a serial device of its own class, as a GENI UART is. */
static int host_probe(device*dev){(void)dev;return 0;}
static int host_putc(device*dev,bool nonblock,uint8_t c){(void)dev;(void)nonblock;(void)c;return 0;}
static serial_driver host_driver={
	.driver={.id="serdev-bridge-host",.name="serdev bridge test host",.type=DRIVER_SERIAL,.probe=host_probe},
	.tty={.name_prefix="ttySBT",.major=248,.minor=0,.index=0,.count=1},
	.putc=host_putc,
};
static int consumer_probe(device*dev){(void)dev;return 0;}
static const driver consumer_driver={.id="serdev-bridge-consumer",.name="serdev bridge test consumer",
	.type=DRIVER_GENERIC,.probe=consumer_probe};
/* A driver for the described child, whose probe result the test chooses. */
static int child_result;
static int child_probe(device*dev){(void)dev;return child_result;}
static const driver child_driver={.id="serdev-bridge-child",.name="serdev bridge test child",
	.type=DRIVER_GENERIC,.probe=child_probe};

static device*make(const driver*drv,device*parent,const char*id,const of_node*of){
	device*dev=device_create_by_driver(drv);
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	if(of)dev->of=*of;
	if(device_register(parent,dev)){free(dev);return NULL;}
	return dev;
}

static const char*child_status(device*host){
	of_node child={0};
	if(machine_description_children(&host->of,MACHINE_DESCRIPTION_BUS_SERDEV,&child,1)!=1)return NULL;
	return machine_description_child_get_status(&child);
}

static bool status_is(device*host,const char*want){
	const char*status=child_status(host);
	if(!status||strcmp(status,want))log_info("described child status %s, wanted %s",status?:"(none)",want);
	return status&&!strcmp(status,want);
}

/* Every tty port this backend has, and how many names point at them. */
static unsigned ports_of(device*backend,unsigned*aliases){
	unsigned count=0,names=0;
	spinlock_lock(&tty_ports_lock);
	for(list*l=list_first(tty_ports);l;l=list_next(l)){
		tty_port*port=container_of(l,tty_port,node);
		if(port->backend!=backend)continue;
		count++,names+=port->aliases;
	}
	spinlock_unlock(&tty_ports_lock);
	if(aliases)*aliases=names;
	return count;
}

static void pause_ms(unsigned ms){task_msleep(ms);}

static device*bridge_device(void){return device_find_by_id("serdev-tty-serdev-bridge-host");}

static void build_fixture(void){
	fdt_create_empty_tree(live,BLOB);
	fdt_setprop_string(live,0,"compatible","test,bridge-board");
	int soc=fdt_add_subnode(live,0,"soc");
	fdt_setprop_string(live,fdt_add_subnode(live,soc,"uart"),"compatible","test,bridge-uart");
	/* A second UART of the same compatible, so the description names this one by path. */
	soc=fdt_path_offset(live,"/soc");
	fdt_setprop_string(live,fdt_add_subnode(live,soc,"uart2"),"compatible","test,bridge-uart");
	soc=fdt_path_offset(live,"/soc");
	int power=fdt_add_subnode(live,soc,"power");
	fdt_setprop(live,power,"pinctrl-names","default\0sleep",14);
	fdt_create_empty_tree(desc,BLOB);
	fdt_setprop_string(desc,0,"compatible",MACHINE_DESCRIPTION_COMPATIBLE);
	fdt_setprop_string(desc,fdt_add_subnode(desc,0,"match-board"),"compatible","test,bridge-board");
	int devices=fdt_add_subnode(desc,0,"devices");
	int pad=fdt_add_subnode(desc,devices,"pad");
	fdt_setprop_string(desc,pad,"match","match-board");
	pad=fdt_path_offset(desc,"/devices/pad");
	fdt_setprop_string(desc,pad,"target-path","/soc/uart");
	int children=fdt_add_subnode(desc,fdt_path_offset(desc,"/devices/pad"),"serdev-children");
	int child=fdt_add_subnode(desc,children,"gamepad");
	fdt_setprop_string(desc,child,"compatible","auxiliaryos,uart-gamepad-mcu");
	child=fdt_path_offset(desc,"/devices/pad/serdev-children/gamepad");
	fdt_setprop_string(desc,child,"power-node","/soc/power");
}

static int node_mode(const char*name){
	char path[64];
	file*fo=NULL;
	snprintf(path,sizeof(path),"/dev/%s",name);
	if(file_open(NULL,&fo,path,FILE_READ)||!fo)return -1;
	int mode=(int)(fo->mode&0777);
	file_close(fo);
	return mode;
}

/*
 * The bridge attaches and comes down from serdev core's work: wait for it a
 * bounded time, so a tree without it fails by name.
 */
static bool attached(struct serdev_controller*c,device*host){
	const char*status=child_status(host);
	return __atomic_load_n(&c->bridge,__ATOMIC_ACQUIRE)&&status&&!strcmp(status,"tty");
}
static void wait_bridge(struct serdev_controller*c,device*host,bool present,unsigned ms){
	for(unsigned i=0;i<ms/5U;i++){
		if(present?attached(c,host):!__atomic_load_n(&c->bridge,__ATOMIC_ACQUIRE))return;
		pause_ms(5);
	}
}

/* DetachTty through the bus, as root calls it: {host: <device id>}. */
static int detach(device*host){
	static ipcbus_writer writer;
	static uint8_t reply[256] __attribute__((aligned(8)));
	const void*data=NULL;
	size_t length=0,reply_length=0;
	int status=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"host");
	ipcbus_write_string(&writer,host->id);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kconn_call(NULL,"/kernel/serdev","DetachTty",data,length,reply,sizeof(reply),&reply_length,&status,2000);
	ipcbus_writer_fini(&writer);
	return r?r:status<0?-status:status;
}

static int run_tests(void){
	char name[32];
	unsigned index=0;
	passed=failed=0;
	build_fixture();
	if(!check(!machine_description_test_activate(desc,fdt_totalsize(desc),live),"activate the description"))return EIO;
	device*host=device_create_by_driver(&host_driver.driver);
	if(!check(host!=NULL,"create the UART host"))return EIO;
	strlcpy(host->id,"serdev-bridge-host",sizeof(host->id));
	host->of=(of_node){.fdt=&live_handle,.node=fdt_path_offset(live,"/soc/uart")};
	check(!device_register(drv_system,host)&&!driver_call_probe(host),"start the UART host");
	check(serdev_controller_has_children(host),"the UART has a described child");
	struct serdev_controller*c=serdev_controller_alloc(host,host,0);
	if(!check(c!=NULL,"allocate the controller"))return EIO;
	c->ops=&fake_ops;
	check(!serdev_controller_add(c)&&c->for_children,"publish a controller made for children");

	/* Before the final pass, the described child's driver fails: the device core says so. */
	of_node described={0};
	check(machine_description_children(&host->of,MACHINE_DESCRIPTION_BUS_SERDEV,&described,1)==1,
		"the described child is found");
	child_result=EIO;
	device*child=make(&child_driver,host,"serdev-bridge-child",&described);
	check(child&&driver_call_probe(child)==EIO&&status_is(host,"failed"),
		"a failed probe of the described child shows failed");

	/* The final pass is over and no driver took the UART: it becomes a tty. */
	serdev_test_boot_settled();
	wait_bridge(c,host,true,3000);
	device*bridge=c->bridge;
	check(bridge&&bridge->status==DEVICE_STARTED&&bridge->driver->type==DRIVER_SERIAL&&
		bridge->features.private_tty&&bridge->parent==host&&c->serdev&&c->serdev->consumer==bridge,
		"a started private serial device under the host holds the client");
	check(status_is(host,"tty"),"the described child's failed probe becomes tty when the bridge takes the UART");
	if(bridge){
		serial_driver*drv=(serial_driver*)bridge->driver;
		written_count=0;
		check(drv->write(bridge,false,(uint8_t*)"hi",2,0)==2&&written_count==2&&!memcmp(written,"hi",2),
			"bytes written to the tty reach the controller");
		uint8_t a=0,b=0;
		check(serdev_controller_receive_buf(c,(const uint8_t*)"ok",2)==2&&!drv->getc(bridge,true,&a)&&
			!drv->getc(bridge,true,&b)&&a=='o'&&b=='k',"bytes the controller receives are read back");
	}
	/* Opening the node starts the tty's own receiver, so it comes after the direct reads. */
	check(!tty_reserved_index(host,&index),"the host has a reserved tty index");
	snprintf(name,sizeof(name),"ttySBT%u",index);
	check(node_mode(name)==0600,"the UART's tty exists at 0600, named after the host's index");

	/* The real population runs again, as a display hotplug makes it: neither device gains a name. */
	unsigned aliases_before=0,aliases_after=0;
	check(ports_of(bridge,&aliases_before)==1,"the bridge has its one private port");
	check(!tty_populate()&&ports_of(bridge,&aliases_after)==1&&aliases_after==aliases_before&&
		!ports_of(host,NULL),"tty_populate() gives neither the bridge nor its host another name or an alias");
	check(tty_populate_backend(bridge)==ENODEV&&tty_populate_backend(host)==ENODEV,
		"neither the bridge nor its host enters tty population");

	/* A later probe of the child, even a successful one, does not change tty. */
	child_result=0;
	device*child2=make(&child_driver,host,"serdev-bridge-child2",&described);
	check(child2&&!driver_call_probe(child2)&&status_is(host,"tty"),"a later bound probe does not overwrite tty");
	child_result=EPROBE_DEFER;
	device*child3=make(&child_driver,host,"serdev-bridge-child3",&described);
	check(child3&&driver_call_probe(child3)==EPROBE_DEFER&&status_is(host,"tty"),
		"a later deferred probe does not overwrite tty");

	/* DetachTty whose close fails once: it says so, and serdev core finishes it with backoff. */
	close_failures=1;
	check(detach(host)==EIO&&c->bridge&&node_mode(name)<0,"a DetachTty whose close fails reports it, its tty already gone");
	wait_bridge(c,host,false,3000);
	check(!c->bridge&&!c->serdev&&!bridge_device()&&status_is(host,MACHINE_DESCRIPTION_STATUS_DETACHED),
		"serdev core finishes the detach: no bridge device, no client, the child shows detached");
	/* Root's handoff holds: neither the boot hook again nor time brings the tty back. */
	serdev_test_boot_settled();
	pause_ms(1500);
	check(!c->bridge&&node_mode(name)<0,"after DetachTty the bridge does not come back by itself");

	/* A later driver that lets go makes it a tty again, under the same name. */
	device*consumer=make(&consumer_driver,host,"serdev-bridge-consumer",NULL);
	if(check(consumer&&!driver_call_probe(consumer),"start a later driver's device")){
		struct serdev_device*d=serdev_device_get(consumer);
		check(d&&!serdev_device_put(d),"a later driver takes the UART and lets it go");
		wait_bridge(c,host,true,3000);
		check(c->bridge&&node_mode(name)==0600,"after the last put the UART is a tty again, under the same name");
	}
	check(!detach(host)&&!c->bridge&&!c->serdev&&!bridge_device()&&node_mode(name)<0,
		"DetachTty through the bus removes the tty, the bridge device and the client");

	/* An attach that fails half-way takes everything down at once and retries once later. */
	/* Another started serial device registers a port under the UART's own name first. */
	static device squatter;
	squatter=(device){.driver=&host_driver.driver,.status=DEVICE_STARTED};
	spinlock_init(&squatter.lock);
	spinlock_init(&squatter.tx_lock);
	strlcpy(squatter.id,"serdev-bridge-squatter",sizeof(squatter.id));
	check(!tty_register_port_mode(name,248,0x900,&squatter,0600),"another port takes the UART's tty name");
	if(consumer){
		struct serdev_device*d=serdev_device_get(consumer);
		check(d&&!serdev_device_put(d),"a later driver lets the UART go again");
	}
	/* The failure is recorded once the attempt is fully taken down: its backoff doubled. */
	for(unsigned i=0;i<600U&&!(__atomic_load_n(&c->retry_ms,__ATOMIC_ACQUIRE)>1000U&&!c->bridge);i++)pause_ms(5);
	check(c->retry_ms==2000U&&!c->bridge&&!c->serdev&&!bridge_device(),
		"a failed attach leaves no bridge device and no client, and backs off once");
	int gone;
	selftest_wait_while((gone=tty_unregister_backend(&squatter))==EBUSY)pause_ms(2);
	check(!gone,"the other port goes away");
	wait_bridge(c,host,true,4000);
	check(c->bridge&&node_mode(name)==0600,"the next retry makes the UART a tty");

	/* The bus finds the controller by its host's id, with a reference. */
	struct serdev_controller*found=serdev_controller_of_host(host);
	bool referenced=found==c&&c->refs==2;
	check(referenced,"a lookup holds a reference to the controller");
	/* Only a referenced lookup is put: without the reference a put would free the controller. */
	if(referenced)serdev_controller_put(found);

	/* Removing the controller takes its bridge away first. */
	/* A controller that is not removed is never put, so a failing tree fails here by name. */
	int removed=serdev_controller_remove(c);
	check(!removed&&!c->bridge&&!bridge_device()&&node_mode(name)<0,
		"removing the controller removes its tty and its bridge device");
	check(removed||!serdev_controller_of_host(host),"a removed controller is not found");
	if(removed){
		log_error("the first controller stays: %s; the rest is skipped",strerror(removed));
		goto out;
	}
	serdev_controller_put(c);

	/* A put that arms the work just before the removal: the removal cancels it for good. */
	c=serdev_controller_alloc(host,host,0);
	if(check(c&&(c->ops=&fake_ops)&&!serdev_controller_add(c),"publish a second controller for the host")&&consumer){
		struct serdev_device*d=serdev_device_get(consumer);
		check(d&&serdev_controller_remove(c)==EBUSY,"a controller with a client is not removed");
		bool gone=d&&!serdev_device_put(d)&&!serdev_controller_remove(c);
		check(gone,"its last put arms the work, then it is removed");
		pause_ms(1500);
		check(!bridge_device()&&!c->bridge,"the removed controller's work never runs");
		if(gone)serdev_controller_put(c);
	}
out:
	if(consumer)(void)device_unregister(consumer);
	if(child3)(void)device_unregister(child3);
	if(child2)(void)device_unregister(child2);
	if(child)(void)device_unregister(child);
	(void)device_unregister(host);
	machine_description_test_activate(NULL,0,NULL);
	log_info("serdev bridge self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(serdev_bridge,"serdev-bridge","serdev tty bridge",run_tests,SELFTEST_DEFAULT);
