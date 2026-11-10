/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/tests/selftest.h>
#include"tty-stream-selftest-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<termios.h>
#include<poll.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/page.h>
#include<kernel/tty/serial.h>

static int fixture_getc(device*dev,bool nonblock,uint8_t*byte){
	tty_test_backing*backing=dev->data;
	tty_test_metrics*metrics=&backing->owner->metrics;
	pid_t reader=task_current()->pid;
	int result;
	(void)nonblock;
	spinlock_lock(&backing->lock);
	if(!metrics->reader)metrics->reader=reader;
	else if(metrics->reader!=reader)metrics->multiple_readers++;
	metrics->active++;
	if(!backing->count)result=-EAGAIN;
	else{
		*byte=backing->rx[backing->head];
		backing->head=(backing->head+1)%sizeof(backing->rx);
		backing->count--;
		__atomic_fetch_add(&metrics->received,1,__ATOMIC_RELEASE);
		result=1;
	}
	metrics->active--;
	spinlock_unlock(&backing->lock);
	return result;
}

static int fixture_putc(device*dev,bool nonblock,uint8_t byte){
	(void)dev;
	(void)nonblock;
	(void)byte;
	return 1;
}

static ssize_t fixture_write(device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags){
	tty_test_backing*backing=dev->data;
	tty_test_metrics*metrics=&backing->owner->metrics;
	(void)nonblock;
	spinlock_lock(&backing->lock);
	metrics->writes++;
	metrics->last_write_flags=flags;
	metrics->last_write_size=MIN(length,sizeof(metrics->last_write));
	memcpy(metrics->last_write,data,metrics->last_write_size);
	size_t room=sizeof(metrics->output)-metrics->output_size;
	size_t copied=MIN(length,room);
	memcpy(metrics->output+metrics->output_size,data,copied);
	metrics->output_size+=copied;
	spinlock_unlock(&backing->lock);
	return (ssize_t)length;
}

static int fixture_drain(device*dev){
	tty_test_backing*backing=dev->data;
	spinlock_lock(&backing->lock);
	backing->owner->metrics.drains++;
	spinlock_unlock(&backing->lock);
	return 0;
}

static int fixture_rx_wait(device*dev,bool nonblock){
	tty_test_backing*backing=dev->data;
	tty_test_metrics*metrics=&backing->owner->metrics;
	bool hold;
	int r=0;
	spinlock_lock(&backing->lock);
	metrics->active++;
	while(!backing->count&&__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)==DEVICE_STARTED){
		if(nonblock){
			r=EAGAIN;
			break;
		}
		__atomic_fetch_add(&metrics->waiters,1,__ATOMIC_RELEASE);
		r=wait_queue_wait_guarded(&backing->rx_wait,&backing->lock);
		__atomic_fetch_sub(&metrics->waiters,1,__ATOMIC_RELEASE);
		if(r)break;
	}
	hold=backing->hold_cancel&&__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED;
	spinlock_unlock(&backing->lock);
	if(hold){
		complete(&backing->cancel_entered);
		while(wait_for_completion(&backing->cancel_release))task_yield();
	}
	spinlock_lock(&backing->lock);
	metrics->active--;
	spinlock_unlock(&backing->lock);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	return r;
}

static void fixture_cancel(device*dev){
	tty_test_backing*backing=dev->data;
	spinlock_lock(&backing->lock);
	backing->owner->metrics.cancels++;
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_REMOVING)backing->owner->metrics.bad_cancel_status++;
	spinlock_unlock(&backing->lock);
	wait_queue_wake_all(&backing->rx_wait);
}

static int fixture_remove(device*dev){
	tty_test_backing*backing=dev->data;
	tty_test_fixture*owner=backing->owner;
	spinlock_lock(&backing->lock);
	owner->metrics.removes++;
	if(owner->metrics.active||owner->metrics.waiters)owner->metrics.removed_while_active++;
	spinlock_unlock(&backing->lock);
	owner->backing=NULL;
	dev->data=NULL;
	free(backing);
	return 0;
}

static const serial_driver fixture_driver={
	.driver={
		.id="tty-stream-selftest-driver",
		.name="TTY stream selftest serial backend",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(tty_test_backing),
		.remove=fixture_remove,
	},
	.getc=fixture_getc,
	.putc=fixture_putc,
	.write=fixture_write,
	.rx_event_wait=fixture_rx_wait,
	.rx_event_cancel=fixture_cancel,
	.tx_drain=fixture_drain,
};

void tty_test_wake_callback(void*context){
	tty_test_wake*wake=context;
	__atomic_fetch_add(&wake->calls,1,__ATOMIC_RELAXED);
	if(!__atomic_load_n(&wake->active,__ATOMIC_ACQUIRE))__atomic_fetch_add(&wake->after_close,1,__ATOMIC_RELAXED);
}

int tty_test_fixture_create(tty_test_fixture*fixture){
	tty_record*records=NULL;
	size_t capacity=0,written=0,total=0;
	int r;
	memzero(fixture,sizeof(*fixture));
	if(!(fixture->backend=device_create_by_driver(&fixture_driver.driver)))RET(ENOMEM);
	fixture->backing=fixture->backend->data;
	fixture->backing->owner=fixture;
	spinlock_init(&fixture->backing->lock);
	fixture->backing->rx_wait=(wait_queue)wait_queue_initiator("tty-fixture-rx");
	completion_init(&fixture->backing->cancel_entered,"tty-fixture-cancel-entered");
	completion_init(&fixture->backing->cancel_release,"tty-fixture-cancel-release");
	strlcpy(fixture->backend->id,"tty-stream-selftest-backend",sizeof(fixture->backend->id));
	__atomic_store_n(&fixture->backend->status,DEVICE_STARTED,__ATOMIC_RELEASE);
	if((r=tty_register_port("tty-stream-test-a",252,31,fixture->backend)))return r;
	if((r=tty_register_port("tty-stream-test-b",252,32,fixture->backend)))return r;
	if((r=tty_inventory_snapshot(NULL,0,&written,&capacity)))return r;
	if(!(records=calloc(capacity,sizeof(*records))))RET(ENOMEM);
	r=tty_inventory_snapshot(records,capacity,&written,&total);
	if(r)goto out;
	for(size_t index=0;index<written;index++){
		if(!strcmp(records[index].name,"tty-stream-test-a"))fixture->ids[0]=records[index].id,fixture->backend_id=records[index].backend_id;
		if(!strcmp(records[index].name,"tty-stream-test-b"))fixture->ids[1]=records[index].id;
	}
	if(!fixture->ids[0]||!fixture->ids[1]){
		r=ENOENT;
		goto out;
	}
	fixture->endpoints[0]=tty_endpoint_get_by_id(fixture->ids[0]);
	fixture->endpoints[1]=tty_endpoint_get_by_id(fixture->ids[1]);
	if(!fixture->endpoints[0]||!fixture->endpoints[1]){
		r=ENODEV;
		goto out;
	}
	if((r=file_open(NULL,&fixture->files[0],"/dev/tty-stream-test-a",FILE_RW|FILE_NONBLOCK)))goto out;
	if((r=file_open(NULL,&fixture->files[1],"/dev/tty-stream-test-b",FILE_RW|FILE_NONBLOCK)))goto out;
	if(!(fixture->mm=mm_new())){
		r=ENOMEM;
		goto out;
	}
	r=mm_map_area(fixture->mm,VIRT_USER_START,PAGE_SIZE,VM_READ|VM_WRITE,VM_ANON|VM_PRIVATE,NULL,0);
out:
	free(records);
	return r;
}

int tty_test_feed(tty_test_fixture*fixture,const void*data,size_t length){
	tty_test_backing*backing=fixture->backing;
	if(!backing)RET(ENODEV);
	spinlock_lock(&backing->lock);
	if(length>sizeof(backing->rx)-backing->count){
		spinlock_unlock(&backing->lock);
		RET(ENOSPC);
	}
	for(size_t index=0;index<length;index++)backing->rx[(backing->head+backing->count+index)%sizeof(backing->rx)]=((const uint8_t*)data)[index];
	backing->count+=length;
	spinlock_unlock(&backing->lock);
	wait_queue_wake_all(&backing->rx_wait);
	return 0;
}

bool tty_test_wait_rx(tty_rx_subscription*subscription,size_t available,uint64_t dropped){
	tty_rx_state state;
	selftest_wait_loop_state("TTY RX reaches expected availability and drop count",
		"expected_available=%zu expected_dropped=%llu matches=0",
		available,(unsigned long long)dropped){
		if(tty_rx_status(subscription,&state)!=0)return false;
		if(state.available==available&&state.dropped==dropped)return true;
		task_msleep(1);
	}
}

bool tty_test_expect_raw(tty_rx_subscription*subscription,const void*data,size_t length){
	uint8_t buffer[128];
	size_t count=0;
	if(length>sizeof(buffer))return false;
	if(!tty_test_wait_rx(subscription,length,0))return false;
	return tty_rx_read(subscription,buffer,sizeof(buffer),&count)==0&&count==length&&!memcmp(buffer,data,length);
}

bool tty_test_expect_line(file*fo,const void*data,size_t length){
	uint8_t buffer[128];
	size_t count=0;
	if(length>sizeof(buffer))return false;
	selftest_wait_loop_state("TTY file becomes readable","expected_bytes=%zu readable=0",length){
		if(file_poll(fo,NULL)&POLLIN)return file_read(fo,buffer,sizeof(buffer),&count)==0&&count==length&&!memcmp(buffer,data,length);
		task_msleep(1);
	}
}

int tty_test_get_termios(tty_test_fixture*fixture,struct termios*termios){
	intn_t result;
	int r=file_ioctl(fixture->files[0],TCGETS,VIRT_USER_START,fixture->mm,&result);
	if(r)return r;
	return mm_copy_from_user(fixture->mm,termios,VIRT_USER_START,sizeof(*termios));
}

int tty_test_set_termios(tty_test_fixture*fixture,const struct termios*termios){
	intn_t result;
	int r=mm_copy_to_user(fixture->mm,VIRT_USER_START,termios,sizeof(*termios));
	if(r)return r;
	return file_ioctl(fixture->files[0],TCSETS,VIRT_USER_START,fixture->mm,&result);
}

void tty_test_reset_output(tty_test_fixture*fixture){
	spinlock_lock(&fixture->backing->lock);
	fixture->metrics.last_write_flags=0;
	fixture->metrics.last_write_size=0;
	fixture->metrics.output_size=0;
	spinlock_unlock(&fixture->backing->lock);
}

int tty_test_remove(tty_test_fixture*fixture){
	int r=EBUSY;
	if(!fixture->backend)return 0;
	selftest_wait_loop_state("TTY backend removal leaves EBUSY","result=%d",r){
		r=driver_call_remove(fixture->backend);
		if(r!=EBUSY)return r;
		task_msleep(1);
	}
}

bool tty_test_fixture_destroy(tty_test_fixture*fixture){
	if(fixture->backing){
		spinlock_lock(&fixture->backing->lock);
		fixture->backing->hold_cancel=false;
		spinlock_unlock(&fixture->backing->lock);
		complete_all(&fixture->backing->cancel_release);
	}
	for(unsigned index=0;index<ARRAY_SIZE(fixture->subscriptions);index++)if(fixture->subscriptions[index]){
		tty_rx_unsubscribe(fixture->subscriptions[index]);
		fixture->subscriptions[index]=NULL;
	}
	for(unsigned index=0;index<ARRAY_SIZE(fixture->files);index++){
		if(fixture->files[index])file_unref(fixture->files[index]),fixture->files[index]=NULL;
		if(fixture->endpoints[index])tty_endpoint_put(fixture->endpoints[index]),fixture->endpoints[index]=NULL;
	}
	if(fixture->mm)mm_unref(fixture->mm),fixture->mm=NULL;
	if(tty_test_remove(fixture))return false;
	if(fixture->backend)device_mem_free_all(fixture->backend),free(fixture->backend),fixture->backend=NULL;
	return true;
}
