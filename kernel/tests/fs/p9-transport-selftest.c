/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "p9-transport-test"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/virtio/virtio.h>
#include"../../fs/9p/9p/p9-private.h"

typedef struct p9_remove_probe{
	unsigned reset_calls;
	unsigned refs_at_reset;
	bool online_at_reset;
}p9_remove_probe;

static p9_remove_probe probe;
static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void p9_test_reset(virtio_device*vdev){
	p9_transport*transport=vdev->driver_data;
	probe.reset_calls++;
	probe.refs_at_reset=transport->refs;
	probe.online_at_reset=__atomic_load_n(&transport->online,__ATOMIC_ACQUIRE);
}

static const virtio_transport_ops p9_test_ops={
	.reset=p9_test_reset,
};

static int p9_transport_self_test(void){
	virtio_device vdev={
		.ops=&p9_test_ops,
	};
	p9_transport*transport=zalloc(sizeof(*transport));
	if(!transport)return ENOMEM;
	mutex_init(&transport->rpc_lock,"p9-test-rpc");
	spinlock_init(&transport->active_lock);
	transport->online=true;
	vdev.driver_data=transport;
	probe=(p9_remove_probe){0};
	passed=failed=0;
	p9_transport_remove(&vdev);
	check(probe.reset_calls==1,"9p removal resets the device once");
	check(probe.refs_at_reset>0,"9p removal owns a teardown reference through reset");
	check(!probe.online_at_reset,"9p removal publishes the offline state before reset");
	return probe.reset_calls==1&&probe.refs_at_reset>0&&!probe.online_at_reset?0:EIO;
}

REGISTER_DRIVER_SELFTEST(
	p9_transport,"p9-transport","virtio-9p teardown lifetime",p9_transport_self_test,
	SELFTEST_DEFAULT
);
