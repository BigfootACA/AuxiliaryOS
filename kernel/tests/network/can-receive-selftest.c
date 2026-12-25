/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * CAN frames a driver hands over from its interrupt handler reach the packet
 * handlers in task context, in order, and none is delivered inside the call.
 */
#define TAG "can-receive-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<net/if_arp.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/net/can.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

#define TEST_FRAMES 8U

typedef struct can_receive_test{
	net_device*dev;
	unsigned received;
	bool ordered,sleepable;
}can_receive_test;

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

static int can_test_open(net_device*dev){
	(void)dev;
	return 0;
}

static int can_test_stop(net_device*dev){
	(void)dev;
	return 0;
}

static int can_test_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev,(void)packet,(void)length;
	return 0;
}

static const net_device_ops can_test_ops={
	.open=can_test_open,
	.stop=can_test_stop,
	.start_xmit=can_test_xmit,
};

static int can_test_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,void*private
){
	can_receive_test*test=private;
	const struct can_frame*frame=packet;
	(void)protocol,(void)info;
	if(dev!=test->dev)return ENOPROTOOPT;
	if(!sched_can_block())test->sleepable=false;
	if(length!=sizeof(*frame)||frame->can_id!=test->received)test->ordered=false;
	__atomic_add_fetch(&test->received,1U,__ATOMIC_RELEASE);
	return 0;
}

static int can_receive_selftest(void){
	can_receive_test test={.ordered=true,.sleepable=true};
	net_packet_handler handler={.protocol=CAN_NET_PROTOCOL,.receive=can_test_receive,.private=&test};
	bool accepted=true;
	passed=failed=0;
	test.dev=netdev_alloc(0,"cantest%d",&can_test_ops);
	if(!check(test.dev!=NULL,"allocate a CAN device"))return EIO;
	test.dev->type=ARPHRD_CAN;
	test.dev->mtu=CAN_MTU;
	if(!check(!netdev_register(test.dev),"register it")){
		netdev_put(test.dev);
		return EIO;
	}
	check(!netdev_set_up(test.dev,true),"bring it up");
	if(check(!net_packet_handler_register(&handler),"listen to its frames")){
		uintn_t flags=irq_save();
		for(unsigned i=0;i<TEST_FRAMES;i++){
			struct can_frame frame={.can_id=i,.len=1};
			if(can_receive(test.dev,&frame,sizeof(frame)))accepted=false;
		}
		irq_restore(flags);
		check(accepted,"frames are taken with interrupts masked");
		selftest_wait_while(__atomic_load_n(&test.received,__ATOMIC_ACQUIRE)<TEST_FRAMES)task_msleep(1);
		check(test.ordered&&test.received==TEST_FRAMES,"each arrives once and in order");
		check(test.sleepable,"handlers run in task context, where their locks may be held");
		check(!net_packet_handler_unregister(&handler),"stop listening");
	}
	(void)netdev_set_up(test.dev,false);
	check(!netdev_unregister(test.dev),"unregister the device");
	netdev_put(test.dev);
	log_info("CAN receive self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(can_receive,"can-receive","CAN frames from interrupt handlers",can_receive_selftest,SELFTEST_DEFAULT);
