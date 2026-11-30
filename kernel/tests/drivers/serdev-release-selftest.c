/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Releasing serdev clients (docs/design/uart-gamepad-mcu.md section 4.5): drain,
 * a retryable close, put only after it; a client its consumer leaves behind is
 * released by serdev core unless a holder took it over.
 */

#define TAG "serdev-release-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/tty/serdev.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* The fake UART: counts calls, and fails its close while close_failures lasts. */
static unsigned drains,closes,close_failures;
static bool drained_before_close,drain_times_out;

static ssize_t fake_write(struct serdev_controller*c,const uint8_t*data,size_t count){(void)c;(void)data;return (ssize_t)count;}
static int fake_open(struct serdev_controller*c){(void)c;return 0;}
/* While close_blocks is set, a close waits in the controller until the test lets it go. */
static bool close_blocks,close_entered;
static int fake_close(struct serdev_controller*c){
	(void)c;
	if(__atomic_load_n(&close_blocks,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&close_entered,true,__ATOMIC_RELEASE);
		for(unsigned i=0;i<1000U&&__atomic_load_n(&close_blocks,__ATOMIC_ACQUIRE);i++)task_msleep(5);
	}
	closes++;
	if(drains)drained_before_close=true;
	if(close_failures){close_failures--;return EIO;}
	return 0;
}
/* A stalled transmitter waits out the timeout it is given. */
static uint64_t drain_timeout;
static int fake_drain(struct serdev_controller*c,uint64_t timeout){
	(void)c;
	drains++,drain_timeout=timeout;
	return drain_times_out?ETIMEDOUT:0;
}
static const struct serdev_controller_ops fake_ops={
	.write_buf=fake_write,.open=fake_open,.close=fake_close,.wait_until_sent=fake_drain,
};

static size_t fake_receive(struct serdev_device*d,const uint8_t*data,size_t count){(void)d;(void)data;return count;}
static const struct serdev_device_ops client_ops={.receive_buf=fake_receive};

/* The host's driver, and a consumer whose probe takes the UART and fails. */
static int host_probe(device*dev){(void)dev;return 0;}
static const driver host_driver={.id="serdev-release-host",.name="serdev release test host",
	.type=DRIVER_GENERIC,.probe=host_probe};
static struct serdev_device*taken;
static int consumer_probe(device*dev){
	if(!(taken=serdev_device_get(dev)))return errno?:ENODEV;
	serdev_device_set_client_ops(taken,&client_ops);
	if(serdev_device_open(taken))return EIO;
	return EIO;
}
static const driver consumer_driver={.id="serdev-release-consumer",.name="serdev release test consumer",
	.type=DRIVER_GENERIC,.probe=consumer_probe};

static device*make(const driver*drv,device*parent,const char*id){
	device*dev=device_create_by_driver(drv);
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	if(device_register(parent,dev)){free(dev);return NULL;}
	return dev;
}

static struct serdev_device*take(struct serdev_controller*c,device*consumer){
	struct serdev_device*d=serdev_device_get(consumer);
	(void)c;
	if(!d)return NULL;
	serdev_device_set_client_ops(d,&client_ops);
	if(serdev_device_open(d)){(void)serdev_device_put(d);return NULL;}
	return d;
}

static int run_tests(void){
	passed=failed=0;
	device*host=make(&host_driver,drv_system,"serdev-release-host");
	if(!check(host&&!driver_call_probe(host),"start the UART's host device"))return EIO;
	struct serdev_controller*c=serdev_controller_alloc(host,host,0);
	if(!check(c!=NULL,"allocate the UART controller"))return EIO;
	c->ops=&fake_ops;
	if(!check(!serdev_controller_add(c),"publish the UART controller"))return EIO;
	device*consumer=make(&host_driver,host,"serdev-release-consumer");
	if(!check(consumer&&!driver_call_probe(consumer),"start a consumer under the host"))return EIO;

	/* The consumer leaves: serdev core drains, closes and puts its client. */
	drains=closes=0,drained_before_close=false;
	struct serdev_device*d=take(c,consumer);
	check(d&&c->serdev==d,"the consumer takes the UART's client");
	serdev_consumer_unbound(consumer);
	check(!c->serdev&&closes==1&&drained_before_close,"an unbound consumer's client is drained, closed and put");

	/* A close that fails keeps the client; the retry releases it. */
	drains=closes=0,close_failures=1;
	d=take(c,consumer);
	serdev_consumer_unbound(consumer);
	check(c->serdev==d&&closes==1,"a failing close keeps the client");
	selftest_wait_while(c->serdev)task_msleep(50);
	check(!c->serdev&&closes==2,"the retry closes and puts it");
	check(drains==1,"the retry only retries the close: TX is drained once");

	/* A stalled transmitter: the drain is bounded at 100 ms, and what it held is counted as dropped. */
	drains=closes=0,close_failures=1,drain_times_out=true;
	d=take(c,consumer);
	serdev_device_hold(d);
	check(serdev_device_release(d)==EIO&&drains==1&&drain_timeout==100&&d->dropped_on_close==1,
		"a stalled drain is bounded at 100 ms and counted as dropped");
	check(!serdev_device_release(d)&&drains==1&&!c->serdev,"the retried release does not drain again");
	drain_times_out=false;

	/* Unregistering a consumer that still has its client open releases it, too. */
	device*leaving=make(&host_driver,host,"serdev-release-leaving");
	if(check(leaving&&!driver_call_probe(leaving),"start a consumer that is unregistered")){
		closes=0;
		d=take(c,leaving);
		check(d&&c->serdev==d,"it takes the UART's client");
		check(!device_unregister(leaving)&&!c->serdev&&closes==1,
			"device_unregister() of a consumer releases its open client");
		free(leaving);
	}

	/* Two releasers of one orphan: the work's runs, an unbind's meanwhile leaves it alone. */
	drains=closes=0,close_failures=1;
	d=take(c,consumer);
	serdev_consumer_unbound(consumer);
	check(c->serdev==d&&c->orphan==d&&closes==1,"a failing close leaves an orphan for the work");
	__atomic_store_n(&close_entered,false,__ATOMIC_RELEASE);
	__atomic_store_n(&close_blocks,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<600U&&!__atomic_load_n(&close_entered,__ATOMIC_ACQUIRE);i++)task_msleep(5);
	check(close_entered,"the work's release is in the controller's close");
	check(c->orphan&&c->claimed_seq==c->orphan_seq,"the work's release has claimed the orphan for itself");
	serdev_test_release_orphan(c);
	check(closes==1&&c->serdev==d,"a second releaser of the claimed orphan does nothing");
	__atomic_store_n(&close_blocks,false,__ATOMIC_RELEASE);
	selftest_wait_while(c->serdev)task_msleep(5);
	check(!c->serdev&&!c->orphan&&closes==2,"the one release closes and puts it, and the orphan is gone with it");
	/*
	 * A new orphan made while an old release finishes: the old client is put,
	 * its claim not yet dropped, when a real unbind leaves a new client. That
	 * unbind releases the new orphan itself, and the old claim never hides it.
	 */
	drains=closes=0,close_failures=1;
	d=take(c,consumer);
	serdev_consumer_unbound(consumer);
	check(c->orphan==d&&closes==1,"a failing close leaves another orphan for the work");
	serdev_test_pause_after_release(true);
	for(unsigned i=0;i<600U&&!serdev_test_release_paused();i++)task_msleep(5);
	check(serdev_test_release_paused()&&!c->serdev&&!c->orphan&&c->claimed_seq,
		"the work's release put its client and still holds its claim");
	device*second=make(&host_driver,host,"serdev-release-second");
	if(check(second&&!driver_call_probe(second),"start a second consumer")){
		closes=0;
		struct serdev_device*d2=take(c,second);
		check(d2&&c->serdev==d2,"the second consumer takes the UART's client meanwhile");
		serdev_consumer_unbound(second);
		check(!c->serdev&&!c->orphan&&closes==1,
			"its unbind releases the new orphan at once, not hidden by the old claim");
	}
	serdev_test_pause_after_release(false);
	for(unsigned i=0;i<600U&&serdev_test_release_paused();i++)task_msleep(5);
	check(!c->claimed_seq||c->claimed_seq!=c->orphan_seq,"the old release drops only its own claim");
	/* A tree that hid the new orphan still releases it now, so the rest of the test runs. */
	if(c->serdev)serdev_test_release_orphan(c);
	if(second&&!device_unregister(second))free(second);

	/* The next consumer that leaves its client is not skipped by a stale orphan. */
	closes=0;
	d=take(c,consumer);
	serdev_consumer_unbound(consumer);
	check(d&&!c->serdev&&!c->orphan&&closes==1,"the next consumer's client is released when it leaves");

	/* A held client is the holder's to release. */
	d=take(c,consumer);
	serdev_device_hold(d);
	serdev_consumer_unbound(consumer);
	check(c->serdev==d,"a held client is not released when its consumer leaves");
	check(!serdev_device_release(d)&&!c->serdev,"its holder releases it");

	/* The production path: a probe that takes the UART and fails leaves nothing behind. */
	device*failing=device_create_by_driver(&consumer_driver);
	if(check(failing!=NULL,"create the failing consumer")){
		strlcpy(failing->id,"serdev-release-failing",sizeof(failing->id));
		check(!device_register(host,failing),"register the failing consumer");
		taken=NULL;
		check(driver_call_probe(failing)==EIO&&taken&&!c->serdev,
			"a failed probe's open client is released by the device core");
		(void)device_unregister(failing);
	}

	(void)device_unregister(consumer);
	/* A controller that is not removed still has a client: it is never put. */
	if(check(!serdev_controller_remove(c),"remove the UART controller"))serdev_controller_put(c);
	(void)device_unregister(host);
	log_info("serdev release self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(serdev_release,"serdev-release","releasing serdev clients",run_tests,SELFTEST_DEFAULT);
