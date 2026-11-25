// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../nettools.h"
#include"netd.h"

#define WG_PATH NETD_KERNEL_BUS "/wireguard"

static int vpn_call(netd*n,ipcbus_call*call,const ipcbus_message*msg,
	const char*method,bool start){
	static const char*const keys[]={
		"name","underlay","address","allowed_ip","endpoint","endpoint_port",
		"listen_port","peer_key","private_key",
	};
	ipcbus_result reply={0};
	ipcbus_writer w;
	int r;
	if(!netd_admin(msg))return netd_call_error(call,EACCES,"root required");
	if(!net_view_key_allowed(msg->value,keys,start?ARRAY_SIZE(keys):1))
		return netd_call_error(call,EINVAL,"invalid VPN fields");
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_view(&w,msg->value);
	if(!r){
		if(ipcbus_call_method_writer(n->bus,WG_PATH,method,&w,&reply)<0)r=errno;
		else if(reply.status)r=-reply.status;
	}
	ipcbus_writer_fini(&w);
	if(!r)r=reply.value.at?netd_call_view(call,reply.value):netd_call_reply(call,NULL);
	ipcbus_result_release(n->bus,&reply);
	return r>0?netd_call_error(call,r,"VPN operation"):r;
}

int netd_method_StartVpn(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;
	return vpn_call(data,call,msg,"Start",true);
}

int netd_method_StopVpn(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;
	return vpn_call(data,call,msg,"Stop",false);
}

int netd_method_VpnStatus(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	(void)bus;
	return vpn_call(data,call,msg,"Status",false);
}
