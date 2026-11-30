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
static int fake_drain(struct serdev_controller*c,uint64_t timeout){(void)c;(void)timeout;return 0;}
static const struct serdev_controller_ops fake_ops={
	.write_buf=fake_write,.open=fake_ok,.close=fake_ok,.wait_until_sent=fake_drain,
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

/* The bridge attaches from serdev core's work: wait for it a bounded time, so a tree without it fails by name. */
static void wait_bridge(struct serdev_controller*c){
	for(unsigned i=0;i<600U&&!__atomic_load_n(&c->bridge,__ATOMIC_ACQUIRE);i++)task_msleep(5);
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

	/* The final pass is over and no driver took the UART: it becomes a tty. */
	serdev_test_boot_settled();
	wait_bridge(c);
	device*bridge=c->bridge;
	check(bridge&&bridge->status==DEVICE_STARTED&&bridge->driver->type==DRIVER_SERIAL&&
		bridge->features.private_tty&&bridge->parent==host&&c->serdev&&c->serdev->consumer==bridge,
		"a started private serial device under the host holds the client");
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
	check(tty_populate_backend(bridge)==ENODEV,"the bridge never enters tty population");
	of_node child={0};
	machine_description_children(&host->of,MACHINE_DESCRIPTION_BUS_SERDEV,&child,1);
	const char*status=machine_description_child_get_status(&child);
	if(!status||strcmp(status,"tty"))log_info("child %d status %s",child.node,status?:"(none)");
	check(status&&!strcmp(status,"tty"),"the described child shows tty");
	machine_description_child_status(&child,"failed");
	status=machine_description_child_get_status(&child);
	check(status&&!strcmp(status,"tty"),"a later failed probe does not overwrite tty");

	/* DetachTty hands the UART on; a driver that leaves makes it a tty again. */
	check(!detach(host)&&!c->bridge&&!c->serdev&&node_mode(name)<0,"DetachTty removes the tty and frees the UART");
	device*consumer=device_create_by_driver(&consumer_driver);
	if(check(consumer!=NULL,"create a later driver's device")){
		strlcpy(consumer->id,"serdev-bridge-consumer",sizeof(consumer->id));
		check(!device_register(host,consumer)&&!driver_call_probe(consumer),"start the later driver's device");
		struct serdev_device*d=serdev_device_get(consumer);
		check(d&&!serdev_device_put(d),"a later driver takes the UART and lets it go");
		wait_bridge(c);
		check(c->bridge&&node_mode(name)==0600,"after the last put the UART is a tty again, under the same name");
		(void)device_unregister(consumer);
	}

	/* Removing the controller takes its bridge away first. */
	check(!serdev_controller_remove(c)&&!c->bridge&&node_mode(name)<0,"removing the controller removes its tty");
	serdev_controller_put(c);
	(void)device_unregister(host);
	machine_description_test_activate(NULL,0,NULL);
	log_info("serdev bridge self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(serdev_bridge,"serdev-bridge","serdev tty bridge",run_tests,SELFTEST_DEFAULT);
