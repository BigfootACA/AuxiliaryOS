// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "phy-match-test"
#include<stdlib.h>
#include<kernel/core/log.h>
#include<kernel/net/phy.h>
#include<kernel/net/netdevice.h>
#include<kernel/tests/selftest.h>

static unsigned matching_removed;
static int matching_error;

static int matching_read(mii_bus*bus,int addr,int reg){
	(void)bus;(void)addr;(void)reg;
	return 0;
}

static int matching_probe(phy_device*phy){
	(void)phy;
	return matching_error;
}

static void matching_remove(phy_device*phy){
	(void)phy;
	matching_removed++;
}

static int matching_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;(void)packet;(void)length;
	return ENOTSUP;
}

static int phy_match_selftest(void){
	static const net_device_ops ops={.start_xmit=matching_xmit};
	static phy_driver first={.name="RAM exact first",.phy_id=0x12345678,.phy_id_mask=UINT32_MAX};
	static phy_driver second={.name="RAM exact second",.phy_id=0x12345678,.phy_id_mask=UINT32_MAX};
	static phy_driver fallback={.name="RAM fallback",.phy_id=0x12345678,.phy_id_mask=UINT32_MAX,
		.fallback=true,.probe=matching_probe,.remove=matching_remove};
	phy_driver*drivers[]={&first,&second,&fallback};
	mii_bus*bus=mdiobus_alloc();
	net_device*netdev=netdev_alloc(0,"phm%d",&ops);
	phy_device*phy=NULL;
	unsigned checks=0,failed=0;
	int r=ENOMEM;
	#define check(ok,message) do{checks++;if(!(ok)){failed++;log_error("FAIL: %s",message);}}while(0)
	if(!bus||!netdev)goto out;
	bus->read=matching_read;
	phy=phy_device_create(bus,0,0x12345678);
	if(!phy)goto out;
	matching_error=0;matching_removed=0;
	for(unsigned i=0;i<ARRAYLEN(drivers);i++)
		if((r=phy_driver_register(drivers[i]))!=0)goto out;
	check(!phy_connect_direct(netdev,phy,NULL,PHY_INTERFACE_MODE_SGMII)&&phy->drv==&second,
		"latest exact match wins ties despite a newer fallback");
	check(second.users==1&&!first.users&&!fallback.users&&
		phy_driver_unregister(&second)==EBUSY,"only the selected driver is pinned while attached");
	check(!phy_disconnect(phy)&&!second.users,"disconnect balances the selected driver reference");
	check(!phy_driver_unregister(&second)&&
		!phy_connect_direct(netdev,phy,NULL,PHY_INTERFACE_MODE_SGMII)&&phy->drv==&first,
		"unregistering the newer exact match reveals the earlier exact match");
	check(!phy_disconnect(phy)&&!first.users&&!phy_driver_unregister(&first),
		"the earlier exact match can unregister after disconnect");
	matching_error=-EIO;
	check(phy_connect_direct(netdev,phy,NULL,PHY_INTERFACE_MODE_SGMII)==EIO&&
		!phy->drv&&!phy->attached_dev&&!fallback.users&&matching_removed==1,
		"failed fallback probe rolls back driver users and attachment once");
	matching_error=0;
	check(!phy_connect_direct(netdev,phy,NULL,PHY_INTERFACE_MODE_SGMII)&&phy->drv==&fallback&&
		fallback.users==1,"fallback-only PHY attaches after a failed probe retry");
	check(!phy_disconnect(phy)&&!fallback.users&&matching_removed==2,
		"fallback disconnect balances users and remove callback");
	r=failed?EIO:0;
out:
	if(phy){
		int cleanup=phy_device_free(phy);
		if(cleanup)return cleanup;
	}
	for(unsigned i=0;i<ARRAYLEN(drivers);i++)if(drivers[i]->registered){
		int cleanup=phy_driver_unregister(drivers[i]);
		if(cleanup)return cleanup;
	}
	if(netdev)netdev_put(netdev);
	if(bus)mdiobus_free(bus);
	log_info("PHY matching self-test: %u checks, %u failures",checks,failed);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(phy_match,"phy-match","PHY exact/fallback matching and rollback",
	phy_match_selftest,SELFTEST_DEFAULT);
