/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "serdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/tty/serdev.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include<kernel/ipc/ipcbus.h>
#include"serdev-tty.h"
#include<kernel/core/log.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/time/timer.h>

static mutex controllers_lock=mutex_initiator("serdev-controllers");
static struct serdev_controller*controllers;

bool serdev_controller_attached(device*host){
	bool found=false;
	if(mutex_lock(&controllers_lock))return true;
	for(struct serdev_controller*c=controllers;c;c=c->next)if(c->host==host){found=true;break;}
	mutex_unlock(&controllers_lock);
	return found;
}

static bool live_children(device*host){
	fdt tree=host?of_node_get_fdt(&host->of):NULL;
	int node;
	if(!tree||host->of.node<0)return false;
	fdt_for_each_subnode(node,tree,host->of.node)
		if(fdt_is_enabled(tree,node)&&fdt_getprop(tree,node,"compatible",NULL))return true;
	return false;
}

/* Live DT children, or children the machine description describes for the UART. */
bool serdev_controller_has_children(device*host){
	if(!host)return false;
	return live_children(host)||
		machine_description_children(&host->of,MACHINE_DESCRIPTION_BUS_SERDEV,NULL,0)>0;
}

#define SERDEV_RETRY_FIRST_MS 1000U
#define SERDEV_RETRY_MAX_MS 60000U
#define SERDEV_DRAIN_MS 100U

static void serdev_controller_work(work_struct*work);
static void serdev_bridge_arm_locked(struct serdev_controller*c,uint64_t delay_ms);

struct serdev_controller*serdev_controller_alloc(device*host,device*parent,size_t size){
	struct serdev_controller*c;
	if(!host||size>SIZE_MAX-sizeof(*c)){errno=EINVAL;return NULL;}
	if(!(c=zalloc(sizeof(*c)+size)))return NULL;
	c->host=host;
	c->dev.parent=parent;
	c->dev.data=size?c+1:NULL;
	mutex_init(&c->lock,"serdev-control");
	mutex_init(&c->receive_lock,"serdev-receive");
	mutex_init(&c->lifecycle_lock,"serdev-lifecycle");
	spinlock_init(&c->event_lock);
	INIT_DELAYED_WORK(&c->work,serdev_controller_work);
	c->retry_ms=SERDEV_RETRY_FIRST_MS;
	return c;
}

int serdev_controller_add(struct serdev_controller*c){
	int r;
	if(!c||!c->ops||!c->ops->write_buf)return EINVAL;
	if(c->host->features.console||c->host->features.logger)return EBUSY;
	if((r=mutex_lock(&controllers_lock)))return r;
	for(struct serdev_controller*p=controllers;p;p=p->next)if(p->host==c->host){r=EEXIST;goto done;}
	c->next=controllers;
	controllers=c;
	c->registered=true;
	/* Made for children, live or described: a UART nobody uses later becomes a tty. */
	c->for_children=serdev_controller_has_children(c->host);
	/* A controller added after the final pass gives its children a moment to probe. */
	serdev_bridge_arm_locked(c,SERDEV_RETRY_FIRST_MS);
done:
	mutex_unlock(&controllers_lock);
	return r;
}

int serdev_controller_remove(struct serdev_controller*c){
	int r;
	if(!c)return EINVAL;
	/* Serdev core's own work holds the controller; it is cancelled first, then the bridge goes. */
	(void)cancel_delayed_work_sync(&c->work);
	if(c->bridge&&(r=serdev_detach_tty(c->host)))return r;
	if((r=mutex_lock(&controllers_lock)))return r;
	if(c->serdev)r=EBUSY;
	else{
		struct serdev_controller**at=&controllers;
		while(*at&&*at!=c)at=&(*at)->next;
		if(!*at)r=ENOENT;
		else{
			*at=c->next;
			c->registered=false;
		}
	}
	mutex_unlock(&controllers_lock);
	return r;
}

void serdev_controller_put(struct serdev_controller*c){
	if(!c)return;
	assert(!c->registered&&!c->serdev);
	free(c);
}

static struct serdev_device*device_alloc_locked(struct serdev_controller*c){
	struct serdev_device*d;
	if(!c->registered||c->serdev){errno=EBUSY;return NULL;}
	if(!(d=zalloc(sizeof(*d))))return NULL;
	d->ctrl=c;
	d->dev.parent=c->host;
	mutex_init(&d->write_lock,"serdev-write");
	completion_init(&d->write_comp,"serdev-tx");
	uintn_t flags=spinlock_lock_irqsave(&c->event_lock);
	__atomic_store_n(&c->serdev,d,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&c->event_lock,flags);
	return d;
}

struct serdev_device*serdev_device_alloc(struct serdev_controller*c){
	struct serdev_device*d;
	int r;
	if(!c){errno=EINVAL;return NULL;}
	if((r=mutex_lock(&controllers_lock))){errno=r;return NULL;}
	d=device_alloc_locked(c);
	mutex_unlock(&controllers_lock);
	return d;
}

struct serdev_device*serdev_device_get_from_node(device*consumer,of_node*controller){
	struct serdev_device*d=NULL;
	int r;
	if(!consumer){errno=EINVAL;return NULL;}
	fdt tree=of_node_get_fdt(&consumer->of);
	int parent=tree?fdt_parent_offset(tree,consumer->of.node):-1;
	if(controller){tree=of_node_get_fdt(controller);parent=controller->node;}
	if((r=mutex_lock(&controllers_lock))){errno=r;return NULL;}
	errno=EPROBE_DEFER;
	for(struct serdev_controller*c=controllers;c;c=c->next){
		if(c->host->status!=DEVICE_STARTED||c->host->unregistering||c->host->remove_pending)continue;
		if((controller||consumer->parent!=c->host)&&
			(!tree||tree!=of_node_get_fdt(&c->host->of)||parent!=c->host->of.node))continue;
		/* A legacy rule names its UART explicitly; children always win over it. */
		if(controller&&serdev_controller_has_children(c->host)){
			log_info("%s: legacy client yields to the UART's children",c->host->id);
			errno=ENODEV;
			break;
		}
		d=device_alloc_locked(c);
		if(d)d->dev.of=consumer->of,d->consumer=consumer;
		break;
	}
	mutex_unlock(&controllers_lock);
	return d;
}

struct serdev_device*serdev_device_get(device*consumer){return serdev_device_get_from_node(consumer,NULL);}

int serdev_device_put(struct serdev_device*d){
	int r;
	if(!d)return EINVAL;
	struct serdev_controller*c=d->ctrl;
	if(d->opened||c->closing)return EBUSY;
	if((r=mutex_lock(&c->receive_lock)))return r;
	if((r=mutex_lock(&controllers_lock))){mutex_unlock(&c->receive_lock);return r;}
	uintn_t flags=spinlock_lock_irqsave(&c->event_lock);
	assert(c->serdev==d);
	__atomic_store_n(&c->serdev,NULL,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&c->event_lock,flags);
	/* The last client is gone: the UART becomes a tty, unless the bridge itself left. */
	if(!(c->bridge&&d->consumer==c->bridge))serdev_bridge_arm_locked(c,SERDEV_RETRY_FIRST_MS);
	mutex_unlock(&controllers_lock);
	mutex_unlock(&c->receive_lock);
	free(d);
	return 0;
}

int serdev_device_open(struct serdev_device*d){
	int r;
	if(!d||!d->ops||!d->ops->receive_buf)return EINVAL;
	struct serdev_controller*c=d->ctrl;
	if((r=mutex_lock(&c->lifecycle_lock)))return r;
	if((r=mutex_lock(&c->lock)))goto done;
	if(d->opened||c->closing)r=EBUSY;
	else if(c->host->status!=DEVICE_STARTED||c->host->unregistering||c->host->remove_pending)r=ENODEV;
	else{
		r=c->ops->open?c->ops->open(c):0;
		if(!r)__atomic_store_n(&d->opened,true,__ATOMIC_RELEASE);
	}
	mutex_unlock(&c->lock);
done:
	mutex_unlock(&c->lifecycle_lock);
	return r;
}

int serdev_device_close(struct serdev_device*d){
	int r;
	if(!d)return EINVAL;
	struct serdev_controller*c=d->ctrl;
	if((r=mutex_lock(&c->lifecycle_lock)))return r;
	if((r=mutex_lock(&c->lock)))goto done;
	if(!d->opened&&!c->closing){mutex_unlock(&c->lock);goto done;}
	c->closing=true;
	__atomic_store_n(&d->opened,false,__ATOMIC_RELEASE);
	complete_all(&d->write_comp);
	mutex_unlock(&c->lock);
	r=c->ops->close?c->ops->close(c):0;
	if(r)goto done;
	/* The controller stopped ingress; drain any callback already admitted. */
	if((r=mutex_lock(&c->receive_lock)))goto done;
	mutex_unlock(&c->receive_lock);
	if((r=mutex_lock(&c->lock)))goto done;
	c->closing=false;
	mutex_unlock(&c->lock);
done:
	mutex_unlock(&c->lifecycle_lock);
	return r;
}

int serdev_device_release(struct serdev_device*d){
	int r;
	if(!d)return EINVAL;
	/* Drain what was written, for a bounded time; the rest is discarded and counted. */
	if(__atomic_load_n(&d->opened,__ATOMIC_ACQUIRE)&&serdev_device_wait_until_sent(d,SERDEV_DRAIN_MS)==ETIMEDOUT)
		d->dropped_on_close++;
	/* A failed close leaves the client closing; this call retries it. */
	if((r=serdev_device_close(d)))return r;
	return serdev_device_put(d);
}

void serdev_device_hold(struct serdev_device*d){
	if(d)__atomic_store_n(&d->held,true,__ATOMIC_RELEASE);
}

/* Release the orphaned client, or try again later with backoff. */
static void serdev_controller_release_orphan(struct serdev_controller*c){
	struct serdev_device*d;
	if(mutex_lock(&controllers_lock))return;
	d=c->orphan;
	mutex_unlock(&controllers_lock);
	if(!d)return;
	int r=serdev_device_release(d);
	if(mutex_lock(&controllers_lock))return;
	if(!r){
		c->orphan=NULL;
		c->retry_ms=SERDEV_RETRY_FIRST_MS;
	}else{
		log_warn("%s: releasing a client its consumer left: %s; retrying in %u ms",
			c->host->id,strerror(r),c->retry_ms);
		(void)mod_delayed_work(system_wq,&c->work,c->retry_ms);
		c->retry_ms=MIN(c->retry_ms*2U,SERDEV_RETRY_MAX_MS);
	}
	mutex_unlock(&controllers_lock);
}

/* The final probe pass is over: from now on a UART nobody uses becomes a tty. */
static bool serdev_boot_settled;

/* Arm the bridge of a controller made for children while no client uses it (controllers_lock). */
static void serdev_bridge_arm_locked(struct serdev_controller*c,uint64_t delay_ms){
	if(!serdev_boot_settled||!c->registered||!c->for_children||c->bridge||c->serdev)return;
	c->bridge_wanted=true;
	(void)mod_delayed_work(system_wq,&c->work,delay_ms);
}

/*
 * The bridge: a serdev-tty device under the host holds the free client, and
 * its private port, named after the host's reserved index, is created at
 * 0600. Each described child of the host then shows "tty".
 */
static int serdev_bridge_attach(struct serdev_controller*c){
	unsigned index;
	int r;
	if((r=tty_reserve_index(c->host,&index)))return r;
	device*dev=device_create_by_driver(&serdev_tty_driver.driver);
	if(!dev)return ENOMEM;
	snprintf(dev->id,sizeof(dev->id),"serdev-tty-%s",c->host->id);
	dev->features.private_tty=true;
	if((r=device_register(c->host,dev))){
		free(dev);
		return r;
	}
	if((r=driver_call_probe(dev))){
		(void)device_unregister(dev);
		return r;
	}
	if((r=tty_register_private_port(dev,c->host,0600))){
		(void)driver_call_remove(dev);
		(void)device_unregister(dev);
		return r;
	}
	if(mutex_lock(&controllers_lock)==0){
		c->bridge=dev,c->bridge_wanted=false;
		mutex_unlock(&controllers_lock);
	}
	of_node children[4];
	int count=machine_description_children(&c->host->of,MACHINE_DESCRIPTION_BUS_SERDEV,children,4);
	for(int i=0;i<count&&i<4;i++)machine_description_child_status(&children[i],"tty");
	log_info("%s: no driver uses the UART; it is a private tty, index %u",c->host->id,index);
	return 0;
}

static void serdev_controller_work(work_struct*work){
	delayed_work*delayed=container_of(work,delayed_work,work);
	struct serdev_controller*c=container_of(delayed,struct serdev_controller,work);
	serdev_controller_release_orphan(c);
	if(mutex_lock(&controllers_lock))return;
	bool attach=c->bridge_wanted&&c->registered&&!c->serdev&&!c->bridge&&!c->orphan;
	mutex_unlock(&controllers_lock);
	if(!attach)return;
	int r=serdev_bridge_attach(c);
	if(!r||mutex_lock(&controllers_lock))return;
	log_warn("%s: the UART cannot become a tty yet: %s; retrying in %u ms",c->host->id,strerror(r),c->retry_ms);
	(void)mod_delayed_work(system_wq,&c->work,c->retry_ms);
	c->retry_ms=MIN(c->retry_ms*2U,SERDEV_RETRY_MAX_MS);
	mutex_unlock(&controllers_lock);
}

struct serdev_controller*serdev_controller_of_host(device*host){
	struct serdev_controller*found=NULL;
	if(!host||mutex_lock(&controllers_lock))return NULL;
	for(struct serdev_controller*c=controllers;c&&!found;c=c->next)
		if(c->host==host&&c->registered)found=c;
	mutex_unlock(&controllers_lock);
	return found;
}

int serdev_detach_tty(device*host){
	struct serdev_controller*c=serdev_controller_of_host(host);
	device*dev=NULL;
	int r;
	if(!c||mutex_lock(&controllers_lock))return ENOENT;
	dev=c->bridge;
	mutex_unlock(&controllers_lock);
	if(!dev)return ENOENT;
	/*
	 * The port first, then the driver: its unbind releases the bridge's client.
	 * A reader that just closed the port winds its receiver down briefly.
	 */
	for(unsigned tries=0;(r=tty_unregister_backend(dev))==EBUSY&&tries<200U;tries++)task_msleep(5);
	if(r)return r;
	if((r=driver_call_remove(dev)))return r;
	(void)device_unregister(dev);
	if(mutex_lock(&controllers_lock)==0){
		c->bridge=NULL,c->bridge_wanted=false;
		mutex_unlock(&controllers_lock);
	}
	log_info("%s: the UART's tty is detached for another driver",host->id);
	return 0;
}

/* After the final probe pass, every controller nobody uses gets its bridge. */
static void serdev_bridge_boot(void){
	if(mutex_lock(&controllers_lock))return;
	serdev_boot_settled=true;
	for(struct serdev_controller*c=controllers;c;c=c->next)serdev_bridge_arm_locked(c,0);
	mutex_unlock(&controllers_lock);
}

REGISTER_PROBE_INIT(serdev_bridge_boot);

/* /kernel/serdev DetachTty {host: <device id>}: root hands a bridged UART on. */
static int serdev_bus_detach(ipcbus_kcall*call,void*priv){
	(void)priv;
	const char*id=ipcbus_view_string(ipcbus_view_get(ipcbus_kcall_request(call),"host"),NULL);
	device*host=id?device_find_by_id(id):NULL;
	int r=host?serdev_detach_tty(host):ENODEV;
	return r?-r:0;
}

static void serdev_bus_init(void){
	ipcbus_kmethod*method;
	int r=ipcbus_kmethod_create("/kernel/serdev","DetachTty",serdev_bus_detach,NULL,&method);
	if(!r)r=ipcbus_kmethod_set_perm(method,0,0,0700,NULL,0);
	if(r)log_warn("DetachTty: %s",strerror(r));
}

REGISTER_TASK_INIT(serdev_bus_init);

#ifdef CONFIG_FULL_SELFTEST
/* Selftests run from a probe-init hook too, before or after this one: they settle explicitly. */
void serdev_test_boot_settled(void){serdev_bridge_boot();}
#endif

void serdev_consumer_unbound(device*consumer){
	struct serdev_controller*found=NULL;
	if(!consumer||mutex_lock(&controllers_lock))return;
	for(struct serdev_controller*c=controllers;c&&!found;c=c->next){
		struct serdev_device*d=c->serdev;
		if(!d||d->consumer!=consumer||__atomic_load_n(&d->held,__ATOMIC_ACQUIRE)||c->orphan)continue;
		c->orphan=d;
		found=c;
	}
	mutex_unlock(&controllers_lock);
	/* A client its consumer left is released by serdev core, which owns it now. */
	if(found)serdev_controller_release_orphan(found);
}

static int client_lock(struct serdev_device*d){
	int r;
	if(!d)return EINVAL;
	struct serdev_controller*c=d->ctrl;
	if((r=mutex_lock(&c->lock)))return r;
	if(d->opened&&!c->closing&&c->host->status==DEVICE_STARTED&&
		!c->host->unregistering&&!c->host->remove_pending)return 0;
	mutex_unlock(&c->lock);
	return ENODEV;
}

ssize_t serdev_device_write_buf(struct serdev_device*d,const uint8_t*data,size_t count){
	int r;
	if(!data||!count)return -EINVAL;
	if((r=client_lock(d)))return -r;
	ssize_t n=d->ctrl->ops->write_buf(d->ctrl,data,count);
	mutex_unlock(&d->ctrl->lock);
	return n;
}

ssize_t serdev_device_write(struct serdev_device*d,const uint8_t*data,size_t count,uint64_t timeout_ms){
	size_t sent=0;
	int r;
	uint64_t start=timer_read_milliseconds();
	if(!d||!data||count>SSIZE_MAX)return -EINVAL;
	if((r=mutex_lock(&d->write_lock)))return -r;
	while(sent<count){
		completion_reinit(&d->write_comp);
		ssize_t n=serdev_device_write_buf(d,data+sent,count-sent);
		if(n<0){r=-n;break;}
		if((size_t)n>count-sent){r=EIO;break;}
		sent+=n;
		if(sent==count||!timeout_ms)break;
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(elapsed>=timeout_ms){r=ETIMEDOUT;break;}
		if(!n&&(r=wait_for_completion_timeout(&d->write_comp,timeout_ms-elapsed)))break;
	}
	mutex_unlock(&d->write_lock);
	return sent?(ssize_t)sent:r?-r:0;
}

unsigned serdev_device_set_baudrate(struct serdev_device*d,unsigned baud){
	int r=client_lock(d);
	if(r){errno=r;return 0;}
	unsigned actual=d->ctrl->ops->set_baudrate?d->ctrl->ops->set_baudrate(d->ctrl,baud):0;
	mutex_unlock(&d->ctrl->lock);
	return actual;
}

int serdev_device_set_flow_control(struct serdev_device*d,bool enable){
	int r=client_lock(d);
	if(r)return r;
	r=d->ctrl->ops->set_flow_control?d->ctrl->ops->set_flow_control(d->ctrl,enable):ENOTSUP;
	mutex_unlock(&d->ctrl->lock);
	return r;
}

int serdev_device_set_rts(struct serdev_device*d,bool enable){
	int r=client_lock(d);
	if(r)return r;
	r=d->ctrl->ops->set_rts?d->ctrl->ops->set_rts(d->ctrl,enable):ENOTSUP;
	mutex_unlock(&d->ctrl->lock);
	return r;
}

int serdev_device_wait_until_sent(struct serdev_device*d,uint64_t timeout_ms){
	int r=client_lock(d);
	if(r)return r;
	r=d->ctrl->ops->wait_until_sent?d->ctrl->ops->wait_until_sent(d->ctrl,timeout_ms):ENOTSUP;
	mutex_unlock(&d->ctrl->lock);
	return r;
}

size_t serdev_controller_receive_buf(struct serdev_controller*c,const uint8_t*data,size_t count){
	size_t n=0;
	if(!c||mutex_lock(&c->receive_lock))return 0;
	struct serdev_device*d=__atomic_load_n(&c->serdev,__ATOMIC_ACQUIRE);
	if(d&&__atomic_load_n(&d->opened,__ATOMIC_ACQUIRE))n=d->ops->receive_buf(d,data,count);
	mutex_unlock(&c->receive_lock);
	return MIN(n,count);
}

void serdev_controller_write_wakeup(struct serdev_controller*c){
	uintn_t flags=spinlock_lock_irqsave(&c->event_lock);
	struct serdev_device*d=c->serdev;
	if(d&&__atomic_load_n(&d->opened,__ATOMIC_ACQUIRE)){
		complete(&d->write_comp);
		if(d->ops->write_wakeup)d->ops->write_wakeup(d);
	}
	spinlock_unlock_irqrestore(&c->event_lock,flags);
}
