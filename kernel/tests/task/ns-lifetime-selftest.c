/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Mount namespace snapshot must never resurrect a namespace whose refcount
 * has reached zero or that has not been published yet: ns_tryget() refuses
 * both, so a snapshot cannot free an in-use namespace behind its owner.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/mnt.h>
#include<kernel/fs/filesystem.h>

static int ns_lifetime_selftest(void){
	ns_common*dead=zalloc(sizeof(*dead));
	ns_common*initial=ns_initial(NS_MNT);
	int r=0;
	if(!dead||!initial)return ENOMEM;
	/* A namespace with no references must never be resurrected. */
	dead->refs=0;
	dead->state=NS_LIVE;
	if(ns_tryget(dead)){
		log_error("ns_tryget resurrected a zero-ref namespace");
		r=EINVAL;
	}
	/* A live, referenced namespace can be taken. */
	dead->refs=1;
	if(!ns_tryget(dead)||dead->refs!=2)r=EINVAL;
	else ns_put(dead);
	/* The boot-wide initial namespace uses the INT_MAX sentinel. */
	if(ns_tryget(initial)!=initial)r=EINVAL;
	else ns_put(initial);
	free(dead);
	return r;
}

REGISTER_DRIVER_SELFTEST(ns_lifetime,"ns-lifetime",
	"mount namespace snapshot never resurrects dead objects",
	ns_lifetime_selftest,SELFTEST_DEFAULT);
