// SPDX-License-Identifier: GPL-2.0-only
#include<kernel/net/masquerade.h>
#include"network-bus.h"

int net_bus_set_masquerade(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*owner=net_bus_arg_string(request,"owner",NULL);
	const char*cidr=net_bus_arg_string(request,"gateway",NULL);
	net_device*lan=NULL,*wan=NULL;
	uint32_t gateway;
	unsigned prefix;
	bool enable;
	int r;
	(void)priv;
	if(!net_bus_admin(call))return -EACCES;
	if(!net_bus_arg_bool(request,"enable",&enable))return -EINVAL;
	mutex_lock_uninterruptible(&net_bus_config_lock);
	r=net_bus_owner_check(call,owner);
	if(r)goto out;
	if(!enable){
		ipv4_masquerade_stop(net_bus_owner_token(owner));
		goto out;
	}
	if((r=net_bus_parse_cidr4(cidr,&gateway,&prefix))||
	   (r=net_bus_link_find(ipcbus_view_get(request,"downstream"),&lan,NULL))||
	   (r=net_bus_link_find(ipcbus_view_get(request,"upstream"),&wan,NULL)))
		goto out;
	r=ipv4_masquerade_start(lan,wan,gateway,prefix,net_bus_owner_token(owner));
out:
	if(wan)netdev_put(wan);
	if(lan)netdev_put(lan);
	mutex_unlock(&net_bus_config_lock);
	return net_bus_status(r);
}
