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
	mutex_init(&c->bridge_lock,"serdev-bridge");
	INIT_DELAYED_WORK(&c->work,serdev_controller_work);
	c->retry_ms=SERDEV_RETRY_FIRST_MS;
	c->refs=1;
	return c;
}

#ifdef CONFIG_FULL_SELFTEST
static int serdev_add_failure;
void serdev_test_fail_next_add(int error){__atomic_store_n(&serdev_add_failure,error,__ATOMIC_RELEASE);}
#endif

int serdev_controller_add(struct serdev_controller*c){
	int r;
	if(!c||!c->ops||!c->ops->write_buf)return EINVAL;
#ifdef CONFIG_FULL_SELFTEST
	if((r=__atomic_exchange_n(&serdev_add_failure,0,__ATOMIC_ACQ_REL)))return r;
#endif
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

static int serdev_bridge_teardown(struct serdev_controller*c);
static void serdev_retry_locked(struct serdev_controller*c,const char*what,int error);

int serdev_controller_remove(struct serdev_controller*c){
	int r;
	if(!c)return EINVAL;
	if((r=mutex_lock(&controllers_lock)))return r;
	if(!c->registered)r=ENOENT;
	/* A client other than the bridge's keeps the controller. */
	else if(c->serdev&&!(c->bridge&&c->serdev->consumer==c->bridge))r=EBUSY;
	else c->removing=true,c->bridge_wanted=false;
	mutex_unlock(&controllers_lock);
	if(r)return r;
	/* Nothing arms the work once removing is set, so it stays cancelled. */
	(void)cancel_delayed_work_sync(&c->work);
	if(!(r=mutex_lock(&c->bridge_lock))){
		r=serdev_bridge_teardown(c);
		mutex_unlock(&c->bridge_lock);
	}
	int locked=mutex_lock(&controllers_lock);
	if(locked)return locked;
	if(!r&&c->serdev)r=EBUSY;
	if(!r){
		struct serdev_controller**at=&controllers;
		while(*at&&*at!=c)at=&(*at)->next;
		if(*at)*at=c->next;
		c->registered=false;
	}else{
		/* Still registered: what was pending goes on, with its backoff. */
		c->removing=false;
		if(c->bridge)c->teardown=true;
		if(c->teardown||c->orphan)serdev_retry_locked(c,"the controller stays",r);
	}
	mutex_unlock(&controllers_lock);
	return r;
}

void serdev_controller_put(struct serdev_controller*c){
	if(!c||__atomic_sub_fetch(&c->refs,1,__ATOMIC_ACQ_REL))return;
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
	/* The orphan is gone with the client, in the same step, so no later consumer is skipped. */
	if(c->orphan==d)c->orphan=NULL;
	/*
	 * The last client is gone: the UART becomes a tty, unless the bridge itself
	 * left. A later driver that lets go ends root's handoff, too.
	 */
	if(!(c->bridge&&d->consumer==c->bridge)){
		c->detached=false;
		serdev_bridge_arm_locked(c,SERDEV_RETRY_FIRST_MS);
	}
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
	/* Drain what was written once, for a bounded time; the rest is discarded and counted. */
	if(!d->drained){
		d->drained=true;
		if(__atomic_load_n(&d->opened,__ATOMIC_ACQUIRE)&&
			serdev_device_wait_until_sent(d,SERDEV_DRAIN_MS)==ETIMEDOUT)d->dropped_on_close++;
	}
	/* A failed close leaves the client closing; this call retries it. */
	if((r=serdev_device_close(d)))return r;
	return serdev_device_put(d);
}

void serdev_device_hold(struct serdev_device*d){
	if(d)__atomic_store_n(&d->held,true,__ATOMIC_RELEASE);
}

/* Release the orphaned client, or try again later with backoff. */
/*
 * Release the orphaned client, or try again later with backoff. One caller at
 * a time claims it, the work or an unbind, and holds a reference to the
 * controller meanwhile; the put that frees the client clears the orphan.
 */
#ifdef CONFIG_FULL_SELFTEST
static bool release_pause,release_paused;
void serdev_test_pause_after_release(bool pause){__atomic_store_n(&release_pause,pause,__ATOMIC_RELEASE);}
bool serdev_test_release_paused(void){return __atomic_load_n(&release_paused,__ATOMIC_ACQUIRE);}
static void release_pause_point(void){
	if(!__atomic_load_n(&release_pause,__ATOMIC_ACQUIRE))return;
	__atomic_store_n(&release_paused,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<1000U&&__atomic_load_n(&release_pause,__ATOMIC_ACQUIRE);i++)task_msleep(5);
	__atomic_store_n(&release_paused,false,__ATOMIC_RELEASE);
}
#endif

static void serdev_controller_release_orphan(struct serdev_controller*c){
	struct serdev_device*d=NULL;
	uint64_t seq=0;
	mutex_lock_uninterruptible(&controllers_lock);
	if(c->orphan&&c->claimed_seq!=c->orphan_seq){
		d=c->orphan,seq=c->orphan_seq;
		c->claimed_seq=seq;
		__atomic_add_fetch(&c->refs,1,__ATOMIC_ACQ_REL);
	}
	mutex_unlock(&controllers_lock);
	if(!d)return;
	int r=serdev_device_release(d);
#ifdef CONFIG_FULL_SELFTEST
	release_pause_point();
#endif
	mutex_lock_uninterruptible(&controllers_lock);
	/* Only this release's claim is dropped: a newer orphan's stays with its own releaser. */
	if(c->claimed_seq==seq)c->claimed_seq=0;
	if(!r)c->retry_ms=SERDEV_RETRY_FIRST_MS;
	else serdev_retry_locked(c,"releasing a client its consumer left",r);
	mutex_unlock(&controllers_lock);
	serdev_controller_put(c);
}

#ifdef CONFIG_FULL_SELFTEST
void serdev_test_release_orphan(struct serdev_controller*c){serdev_controller_release_orphan(c);}
#endif

/* One backoff for every failure of this controller's work (controllers_lock). */
static void serdev_retry_locked(struct serdev_controller*c,const char*what,int error){
	if(!c->registered||c->removing)return;
	log_warn("%s: %s: %s; retrying in %u ms",c->host->id,what,strerror(error),c->retry_ms);
	(void)mod_delayed_work(system_wq,&c->work,c->retry_ms);
	c->retry_ms=MIN(c->retry_ms*2U,SERDEV_RETRY_MAX_MS);
}

/* The final probe pass is over: from now on a UART nobody uses becomes a tty. */
static bool serdev_boot_settled;

/* Arm the bridge of a controller made for children while no client uses it (controllers_lock). */
static void serdev_bridge_arm_locked(struct serdev_controller*c,uint64_t delay_ms){
	if(!serdev_boot_settled||!c->registered||c->removing||c->detached||!c->for_children||
		c->bridge||c->serdev)return;
	c->bridge_wanted=true;
	(void)mod_delayed_work(system_wq,&c->work,delay_ms);
}

static void serdev_bridge_free(device*dev){
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

static void serdev_children_status(struct serdev_controller*c,const char*status){
	of_node children[4];
	int count=machine_description_children(&c->host->of,MACHINE_DESCRIPTION_BUS_SERDEV,children,4);
	for(int i=0;i<count&&i<4;i++)machine_description_child_status(&children[i],status);
}

static void serdev_set_bridge(struct serdev_controller*c,device*dev){
	mutex_lock_uninterruptible(&controllers_lock);
	c->bridge=dev;
	mutex_unlock(&controllers_lock);
}

/*
 * Takes the bridge down, step by step, each step only once (bridge_lock):
 * its port, then its client (released here, not left to an unbind), then the
 * device itself. A failed step stops it; the next call resumes there.
 */
static int serdev_bridge_teardown(struct serdev_controller*c){
	device*dev=c->bridge;
	int r=0;
	if(!dev)return 0;
	if(serdev_tty_has_port(dev)){
		/* A reader that just closed the port winds its receiver down briefly. */
		for(unsigned tries=0;(r=tty_unregister_backend(dev))==EBUSY&&tries<200U;tries++)task_msleep(5);
		if(r)return r;
		serdev_tty_set_port(dev,false);
	}
	struct serdev_device*d=serdev_tty_client(dev);
	if(d){
		if((r=serdev_device_release(d)))return r;
		(void)serdev_tty_take_client(dev);
	}
	if((r=device_unregister(dev)))return r;
	serdev_bridge_free(dev);
	mutex_lock_uninterruptible(&controllers_lock);
	c->bridge=NULL;
	c->teardown=false;
	mutex_unlock(&controllers_lock);
	serdev_children_status(c,MACHINE_DESCRIPTION_STATUS_DETACHED);
	return 0;
}

/*
 * The bridge (bridge_lock): a serdev-tty device under the host holds the
 * free client, and its private port, named after the host's reserved index,
 * is created at 0600. Each described child of the host then shows "tty".
 * It is recorded as the bridge from its registration, so every failure after
 * that is a teardown, done here, or by the work when a step of it fails.
 */
static int serdev_bridge_attach(struct serdev_controller*c){
	unsigned index;
	int r;
	if((r=tty_reserve_index(c->host,&index)))return r;
	device*dev=device_create_by_driver(&serdev_tty_driver.driver);
	if(!dev)return errno?:ENOMEM;
	snprintf(dev->id,sizeof(dev->id),"serdev-tty-%s",c->host->id);
	dev->features.private_tty=true;
	serdev_tty_set_controller(dev,c);
	if((r=device_register(c->host,dev))){
		serdev_bridge_free(dev);
		return r;
	}
	serdev_set_bridge(c,dev);
	if(!(r=driver_call_probe(dev))&&!(r=tty_register_private_port(dev,c->host,0600)))
		serdev_tty_set_port(dev,true);
	if(r){
		if(serdev_bridge_teardown(c)){
			mutex_lock_uninterruptible(&controllers_lock);
			c->teardown=true;
			mutex_unlock(&controllers_lock);
		}
		return r;
	}
	serdev_children_status(c,"tty");
	log_info("%s: no driver uses the UART; it is a private tty, index %u",c->host->id,index);
	return 0;
}

static void serdev_controller_work(work_struct*work){
	delayed_work*delayed=container_of(work,delayed_work,work);
	struct serdev_controller*c=container_of(delayed,struct serdev_controller,work);
	const char*what="the UART cannot become a tty yet";
	int r=0;
	serdev_controller_release_orphan(c);
	if(mutex_lock(&c->bridge_lock))return;
	if(c->teardown&&(r=serdev_bridge_teardown(c)))what="its tty cannot be taken down";
	else{
		mutex_lock_uninterruptible(&controllers_lock);
		bool attach=c->bridge_wanted&&c->registered&&!c->removing&&!c->detached&&
			!c->serdev&&!c->bridge&&!c->orphan;
		mutex_unlock(&controllers_lock);
		if(attach&&!(r=serdev_bridge_attach(c))){
			mutex_lock_uninterruptible(&controllers_lock);
			c->bridge_wanted=false;
			c->retry_ms=SERDEV_RETRY_FIRST_MS;
			mutex_unlock(&controllers_lock);
		}
	}
	if(r){
		mutex_lock_uninterruptible(&controllers_lock);
		serdev_retry_locked(c,what,r);
		mutex_unlock(&controllers_lock);
	}
	mutex_unlock(&c->bridge_lock);
}

/* A registered controller, by host or by the host's id, with a reference (controllers_lock). */
static struct serdev_controller*controller_get_locked(device*host,const char*id){
	for(struct serdev_controller*c=controllers;c;c=c->next){
		if(!c->registered||c->removing)continue;
		if(host?c->host!=host:strcmp(c->host->id,id))continue;
		__atomic_add_fetch(&c->refs,1,__ATOMIC_ACQ_REL);
		return c;
	}
	return NULL;
}

struct serdev_controller*serdev_controller_of_host(device*host){
	struct serdev_controller*found;
	if(!host||mutex_lock(&controllers_lock))return NULL;
	found=controller_get_locked(host,NULL);
	mutex_unlock(&controllers_lock);
	return found;
}

/* DetachTty on a referenced controller: root's handoff holds until a later driver lets go. */
static int serdev_detach_controller(struct serdev_controller*c){
	int r;
	if((r=mutex_lock(&c->bridge_lock)))return r;
	mutex_lock_uninterruptible(&controllers_lock);
	bool present=c->registered&&!c->removing&&c->bridge;
	if(present)c->detached=true,c->bridge_wanted=false;
	mutex_unlock(&controllers_lock);
	if(!present)r=ENOENT;
	else if((r=serdev_bridge_teardown(c))){
		/* Serdev core finishes it with backoff; a later call resumes it as well. */
		mutex_lock_uninterruptible(&controllers_lock);
		c->teardown=true;
		serdev_retry_locked(c,"its tty cannot be detached yet",r);
		mutex_unlock(&controllers_lock);
	}else log_info("%s: the UART's tty is detached for another driver",c->host->id);
	mutex_unlock(&c->bridge_lock);
	return r;
}

int serdev_detach_tty(device*host){
	struct serdev_controller*c=serdev_controller_of_host(host);
	if(!c)return ENOENT;
	int r=serdev_detach_controller(c);
	serdev_controller_put(c);
	return r;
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
	struct serdev_controller*c=NULL;
	if(!id)return -EINVAL;
	/* The controller is found by its host's id and referenced, never through a bare device pointer. */
	if(!mutex_lock(&controllers_lock)){
		c=controller_get_locked(NULL,id);
		mutex_unlock(&controllers_lock);
	}
	if(!c)return -ENODEV;
	int r=serdev_detach_controller(c);
	serdev_controller_put(c);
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
		/* The consumer may be freed next: serdev core owns the client from here. */
		d->consumer=NULL;
		c->orphan=d;
		/* Numbers start at 1, so a claim of 0 is no claim. */
		if(!++c->orphan_seq)c->orphan_seq=1;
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
