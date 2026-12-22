/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "serdev-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/wait-event.h>
#include<kernel/tests/selftest.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<libfdt.h>
#include<stdio.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tty/serdev.h>
#include<kernel/tty/tty-stream.h>
#include"../../drivers/serial/msm-geni-private.h"

struct serial_test{
	device dev;
	geni_port port;
	geni_wrapper wrapper;
	uint32_t wrapper_regs[2];
	clk_hw clock_hw;
	clk clock;
	uint64_t rate;
	struct serdev_controller_ops ops;
	struct serdev_device*client;
	wait_queue received;
	unsigned bytes,corrupt;
	bool partial;
};

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

static uint64_t clock_rate(clk_hw*hw,uint64_t parent){
	struct serial_test*t=hw->private;
	(void)parent;
	return t->rate;
}

static int clock_set(clk_hw*hw,uint64_t rate,uint64_t parent){
	struct serial_test*t=hw->private;
	(void)parent;
	t->rate=rate;
	return 0;
}

static const clk_ops clock_ops={.recalc_rate=clock_rate,.set_rate=clock_set};

/* RAM models FIFO status; the real GENI data and configuration callbacks run. */
static int model_open(struct serdev_controller*c){
	geni_port*port=serdev_controller_get_drvdata(c);
	port->rx_buffer=(geni_buffer){.data=malloc(65536),.size=65536};
	port->tx_buffer=(geni_buffer){.data=malloc(8192),.size=8192};
	if(!port->rx_buffer.data||!port->tx_buffer.data){
		free(port->rx_buffer.data);
		free(port->tx_buffer.data);
		port->rx_buffer=(geni_buffer){0};
		port->tx_buffer=(geni_buffer){0};
		return ENOMEM;
	}
	port->io_active=true;
	port->flow=port->rts=true;
	return 0;
}

static size_t receive_buf(struct serdev_device*d,const uint8_t*data,size_t count){
	struct serial_test*t=serdev_device_get_drvdata(d);
	unsigned bytes=__atomic_load_n(&t->bytes,__ATOMIC_RELAXED);
	if(!t->partial){count=MIN(count,13U);t->partial=true;}
	for(size_t i=0;i<count;i++){
		if(data[i]!=(uint8_t)bytes)t->corrupt++;
		bytes++;
	}
	__atomic_store_n(&t->bytes,bytes,__ATOMIC_RELEASE);
	wait_queue_wake_all(&t->received);
	return count;
}

static const struct serdev_device_ops client_ops={.receive_buf=receive_buf};

static bool drain_model(struct serial_test*t){
	geni_port*p=&t->port;
	unsigned budget=8192;
	while(p->tx_active&&budget--){
		bool wake=false;
		unsigned count=p->tx_remaining;
		uint32_t word;
		uintn_t flags=spinlock_lock_irqsave(&p->rx_lock);
		if(count){
			mmio_write32(p->se.base+SE_GENI_TX_FIFO_STATUS,0);
			mmio_write32(p->se.base+SE_GENI_M_IRQ_STATUS,M_TX_FIFO_WATERMARK_EN);
			msm_geni_uart_service_tx_locked(p,&wake);
			count-=p->tx_remaining;
			word=mmio_read32(p->se.base+SE_GENI_TX_FIFOn);
			if(count>4){spinlock_unlock_irqrestore(&p->rx_lock,flags);return false;}
			for(unsigned i=0;i<count;i++)
				if(!msm_geni_uart_store_rx_locked(p,word>>(8U*i))){
					spinlock_unlock_irqrestore(&p->rx_lock,flags);
					return false;
				}
		}else{
			mmio_write32(p->se.base+SE_GENI_TX_FIFO_STATUS,1);
			mmio_write32(p->se.base+SE_GENI_M_IRQ_STATUS,M_CMD_DONE_EN);
			msm_geni_uart_service_tx_locked(p,&wake);
		}
		mmio_write32(p->se.base+SE_GENI_M_IRQ_STATUS,0);
		spinlock_unlock_irqrestore(&p->rx_lock,flags);
		if(wake){
			wait_queue_wake_all(&p->rx_event);
			serdev_controller_write_wakeup(p->serdev);
		}
	}
	return !p->tx_active&&!p->io_error;
}

static bool receive_until(struct serial_test*t,unsigned bytes){
	schedule_delayed_work(&t->port.receive_work,0);
	if(selftest_wait_event(&t->received,__atomic_load_n(&t->bytes,__ATOMIC_ACQUIRE)==bytes))return false;
	flush_delayed_work(&t->port.receive_work);
	return true;
}

static void test_loopback(void){
	struct serial_test*t=zalloc(sizeof(*t));
	uint8_t data[1024];
	serial_configuration config;
	unsigned sent=0;
	bool throttled=false;
	if(!check(t!=NULL,"allocate a GENI UART model"))return;
	geni_port*p=&t->port;
	t->dev.status=DEVICE_STARTED;
	t->dev.driver=driver_find_by_id("msm-geni-uart");
	t->dev.data=p;
	msm_geni_uart_runtime_init(p);
	p->se.dev=&t->dev;
	p->se.base=zalloc(0x2000);
	if(!check(p->se.base!=NULL,"allocate UART register storage"))goto done;
	t->wrapper.base=(uint8_t*)t->wrapper_regs;
	t->wrapper_regs[1]=0x20050000;
	p->se.wrapper=&t->wrapper;
	t->clock_hw=(clk_hw){.name="serdev-test-clock",.ops=&clock_ops,.private=t};
	t->clock=(clk){.hw=&t->clock_hw};
	p->se.clock=&t->clock;
	p->se.clk_perf_tbl[0]=7372800;
	p->se.clk_perf_tbl[1]=51200000;
	p->se.num_clk_levels=2;
	p->runtime_ready=p->resources_on=true;
	t->received=(wait_queue)wait_queue_initiator("serdev-model-rx");
	mmio_write32(p->se.base+GENI_FW_REVISION_RO,GENI_SE_UART<<FW_REV_PROTOCOL_SHFT);
	mmio_write32(p->se.base+SE_HW_PARAM_0,16U<<TX_FIFO_DEPTH_SHFT);
	mmio_write32(p->se.base+SE_HW_PARAM_1,16U<<RX_FIFO_DEPTH_SHFT);
	if(!check(!msm_geni_uart_serdev_add(p),"register the real GENI serdev controller"))goto done;
	t->ops=*p->serdev->ops;
	t->ops.open=model_open;
	p->serdev->ops=&t->ops;
	t->client=serdev_device_alloc(p->serdev);
	if(!check(t->client!=NULL,"bind a kernel UART consumer"))goto done;
	serdev_device_set_drvdata(t->client,t);
	serdev_device_set_client_ops(t->client,&client_ops);
	check(!serdev_device_alloc(p->serdev)&&errno==EBUSY,"a controller has one exclusive consumer");
	if(!check(!serdev_device_open(t->client),"open the modeled FIFO transport"))goto done;
	check(serdev_device_open(t->client)==EBUSY&&serdev_controller_remove(p->serdev)==EBUSY,
		"open clients pin controller lifetime");
	check(serdev_device_set_baudrate(t->client,3200000)==3200000&&t->rate==51200000,
		"3.2 Mbaud uses the selected source clock and oversampling divisor");
	check(!serial_call_get_configuration(&t->dev,&config)&&config.baud_rate==3200000&&config.data_bits==8,
		"the serial configuration API reports the active rate");
	check(!serdev_device_set_baudrate(t->client,8000000)&&p->baud_rate==3200000,
		"an unavailable rate preserves the previous configuration");
	check(!serdev_device_set_flow_control(t->client,false)&&(mmio_read32(p->se.base+0x25c)&BIT(1)),
		"disabling hardware flow masks CTS");
	check(!serdev_device_set_flow_control(t->client,true)&&!(mmio_read32(p->se.base+0x25c)&BIT(1)),
		"enabling hardware flow restores CTS gating");
	check(!serdev_device_set_rts(t->client,false)&&(mmio_read32(p->se.base+0x2ac)&BIT(1)),
		"RTS can stop the peer");
	check(!serdev_device_set_rts(t->client,true)&&!mmio_read32(p->se.base+0x2ac),
		"RTS can return to hardware flow control");
	check(serial_call_write(&t->dev,true,data,1)==-EBUSY,
		"ordinary serial writes cannot corrupt the kernel transport");
	const serial_driver*driver=(const serial_driver*)t->dev.driver;
	check(driver&&driver->lend(&t->dev,true)==EBUSY,"firmware cannot borrow an owned data port");
	cancel_delayed_work_sync(&p->receive_work);
	p->tx_fifo_depth=1;
	for(unsigned i=0;i<sizeof(data);i++)data[i]=i;
	mmio_write32(p->se.base+SE_GENI_TX_FIFO_STATUS,1);
	for(unsigned i=0;i<8;i++){
		if(!check(serdev_device_write(t->client,data,sizeof(data),100)==sizeof(data),
			"queued TX returns while the modeled FIFO is blocked"))goto done;
		sent+=sizeof(data);
	}
	check(!serdev_device_write_buf(t->client,data,1),"a full TX queue applies backpressure");
	check(serdev_device_wait_until_sent(t->client,2)==ETIMEDOUT,"a stopped transmitter has a bounded drain wait");
	if(!check(drain_model(t),"TX interrupts move queued data into the RX FIFO model"))goto done;
	for(unsigned i=0;i<60;i++){
		mmio_write32(p->se.base+SE_GENI_TX_FIFO_STATUS,1);
		if(serdev_device_write(t->client,data,sizeof(data),100)!=sizeof(data)||!drain_model(t)){
			check(false,"continue FIFO loopback across ring boundaries");
			goto done;
		}
		sent+=sizeof(data);
		if(p->rx_throttled){
			throttled=true;
			check(mmio_read32(p->se.base+0x2ac)&BIT(1),"RX high water deasserts RTS before overflow");
			if(!check(receive_until(t,sent),"a partially accepting client drains the large RX ring"))goto done;
			check(!p->rx_throttled&&!mmio_read32(p->se.base+0x2ac),"RX low water releases backpressure");
		}
	}
	check(receive_until(t,sent)&&sent==69632&&!t->corrupt&&!p->rx_overruns,
		"69632 loopback bytes survive wrapping and partial receive without loss");
	check(throttled,"loopback exercised software RX backpressure");
	check(!serdev_device_wait_until_sent(t->client,100),"command completion finishes the transmitter");
done:
	if(t->client){
		if(!check(!serdev_device_close(t->client),"close drains UART callbacks"))return;
		if(!check(!serdev_device_put(t->client),"release the serial consumer"))return;
	}
	if(p->serdev&&!check(!msm_geni_uart_serdev_remove(p),"remove the drained controller"))return;
	free(p->se.base);
	free(t);
}

/*
 * A serdev port is started only when its client opens it (as Linux), so a
 * port that was never opened has no SE resources on: stopping it must not
 * touch a register, which would be an unclocked access.
 */
static void test_unopened_stop(void){
	geni_port*p=zalloc(sizeof(*p));
	uint8_t*regs=zalloc(0x2000);
	bool untouched=true;
	if(!check(p&&regs,"allocate an unopened GENI UART"))goto done;
	memset(regs,0xa5,0x2000);
	msm_geni_uart_runtime_init(p);
	p->se.base=regs;
	check(!msm_geni_uart_stop_io(p),"stop an unopened serdev port");
	for(size_t i=0;i<0x2000;i++)untouched&=regs[i]==0xa5;
	check(untouched,"an unopened serdev port's SE registers are never accessed");
done:
	free(regs);
	free(p);
}

static void test_detached_drain(void)
{
	const driver *base = driver_find_by_id("msm-geni-uart");
	const serial_driver *serial = (const serial_driver *)base;
	device *dev;
	geni_port *port;

	if (!check(base && base->type == DRIVER_SERIAL,
		   "find the production GENI UART driver"))
		return;
	if (!check(!serial->tx_drain,
		   "production GENI UART has no reboot drain callback"))
		return;
	dev = device_create_by_driver(base);
	if (!check(dev, "allocate a detached GENI drain device"))
		return;
	port = dev->data;
	msm_geni_uart_runtime_init(port);
	port->se.dev = dev;
	port->se.base = zalloc(0x2000);
	port->early_configured = true;
	port->runtime_ready = true;
	port->resources_on = true;

	memcpy(dev->id, "serdev-detached-geni", sizeof("serdev-detached-geni"));

	if (!check(!device_register(drv_system, dev), "register a detached GENI drain device")) {
		free(port->se.base);
		free(dev->data);
		free(dev);
		return;
	}
	dev->status = DEVICE_STARTED;
	msm_geni_uart_release_resources(port);
	serial_drain_all();
	check(serial_call_drain(dev) == ENODEV,
	      "reboot drain rejects a detached production GENI UART");
	check(!device_unregister(dev), "unregister the detached GENI drain device");
	free(port->se.base);
	free(dev->data);
	free(dev);
}

static ssize_t blocker_write(struct serdev_controller*c,const uint8_t*data,size_t count){(void)c;(void)data;return (ssize_t)count;}
static const struct serdev_controller_ops blocker_ops={.write_buf=blocker_write};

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
 * A UART with children whose serdev setup fails before any client exists
 * stays a tty: root's only, under its reserved name (uart-gamepad-mcu 4.5).
 * A host another controller owns is not a fallback: it is that controller's.
 */
static void test_fallback(void){
	static uint8_t tree[1024] __attribute__((aligned(8)));
	static fdt tree_handle=tree;
	struct serial_test*t=zalloc(sizeof(*t));
	char name[32];
	unsigned index=0;
	if(!check(t!=NULL,"allocate a GENI UART model for the fallback"))return;
	fdt_create_empty_tree(tree,sizeof(tree));
	int uart=fdt_add_subnode(tree,0,"uart");
	fdt_setprop_string(tree,fdt_add_subnode(tree,uart,"client"),"compatible","test,fallback-client");
	geni_port*p=&t->port;
	t->dev.status=DEVICE_STARTED;
	t->dev.driver=driver_find_by_id("msm-geni-uart");
	t->dev.data=p;
	strlcpy(t->dev.id,"serdev-fallback-uart",sizeof(t->dev.id));
	t->dev.of=(of_node){.fdt=&tree_handle,.node=fdt_path_offset(tree,"/uart")};
	p->se.dev=&t->dev;
	const serial_tty*meta=&((serial_driver*)t->dev.driver)->tty;

	/* Another controller owns the host: GENI's attach fails, and it makes no tty. */
	struct serdev_controller*blocker=serdev_controller_alloc(&t->dev,&t->dev,0);
	if(check(blocker!=NULL,"allocate a controller that takes the host first")){
		blocker->ops=&blocker_ops;
		check(!serdev_controller_add(blocker),"publish it");
		check(msm_geni_uart_attach(p)==EEXIST&&!p->serdev&&!t->dev.features.tty_restricted,
			"a host another controller owns is no fallback: the attach fails");
		t->dev.features.tty_restricted=false;
		check(!serdev_controller_remove(blocker),"remove the first controller");
		serdev_controller_put(blocker);
	}

	/* The serdev setup itself fails: the UART is probed as a root-only tty under its reserved name. */
	serdev_test_fail_next_add(ENOMEM);
	check(serdev_controller_has_children(&t->dev)&&!msm_geni_uart_attach(p)&&!p->serdev&&
		t->dev.features.tty_restricted&&!tty_reserved_index(&t->dev,&index),
		"a failed serdev setup leaves the UART probed, restricted, with its name reserved");
	/* A tree where the setup did not fail leaves a controller behind; it is removed so nothing points at the model. */
	if(p->serdev&&!serdev_controller_remove(p->serdev)){serdev_controller_put(p->serdev);p->serdev=NULL;}
	snprintf(name,sizeof(name),"%s%u",meta->name_prefix,index);
	check(!tty_populate_backend(&t->dev)&&node_mode(name)==0600,
		"its own tty node exists at 0600 under the reserved name");
	int gone;
	selftest_wait_while((gone=tty_unregister_backend(&t->dev))==EBUSY)task_yield();
	check(!gone&&node_mode(name)<0,"the fallback tty goes away with its backend");
	free(t);
}

static int serdev_selftest(void){
	passed=failed=0;
	test_loopback();
	test_unopened_stop();
	test_detached_drain();
	test_fallback();
	log_info("Serial device self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(serdev,"serdev","GENI UART serdev and FIFO loopback",serdev_selftest,SELFTEST_DEFAULT);
