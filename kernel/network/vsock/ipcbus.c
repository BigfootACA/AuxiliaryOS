// SPDX-License-Identifier: LGPL-3.0-or-later
/* AF_VSOCK transport identity and state on ipcbus. */

#define TAG "vsock-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/net/vsock.h>
#include<kernel/task/sync.h>

#define VSOCK_BUS_PATH "/kernel/network/vsock"

static ipcbus_kproperty*local_cid_prop;
static ipcbus_kproperty*transport_prop;
static ipcbus_kproperty*state_prop;
static ipcbus_kproperty*capabilities_prop;
static ipcbus_kchannel*changed;
static mutex vsock_ipcbus_lock=mutex_initiator("vsock-ipcbus");
static uint64_t generation=1;
static bool ready;

static int vsock_local_cid_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	return ipcbus_write_int(w,vsock_transport_local_cid());
}

static int vsock_transport_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	const char*name=vsock_transport_name();
	(void)read;(void)priv;
	return ipcbus_write_string(w,name?name:"none");
}

static int vsock_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"online");ipcbus_write_bool(w,vsock_transport_online());
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,MIN(__atomic_load_n(&generation,__ATOMIC_ACQUIRE),
		(uint64_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int vsock_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	const char*name=vsock_transport_name();
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"streams");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"seqpacket");
	ipcbus_write_bool(w,name&&!strcmp(name,"virtio"));
	ipcbus_write_key(w,"max_payload_bytes");
	ipcbus_write_int(w,vsock_transport_max_payload());
	ipcbus_write_key(w,"control_device");
	ipcbus_write_string(w,"/dev/vsock");
	ipcbus_write_key(w,"get_local_cid_ioctl");
	ipcbus_write_string(w,"IOCTL_VM_SOCKETS_GET_LOCAL_CID");
	ipcbus_write_map_end(w);
	return w->error;
}

void vsock_ipcbus_notify(void){
	ipcbus_writer w;
	const void*data;
	size_t length;
	uint64_t current;
	if(!__atomic_load_n(&ready,__ATOMIC_ACQUIRE))return;
	current=__atomic_add_fetch(&generation,1,__ATOMIC_ACQ_REL);
	if(!current)current=__atomic_add_fetch(&generation,1,__ATOMIC_ACQ_REL);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(current,(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"local_cid");
	ipcbus_write_int(&w,vsock_transport_local_cid());
	ipcbus_write_key(&w,"online");
	ipcbus_write_bool(&w,vsock_transport_online());
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&changed)
		(void)ipcbus_kchannel_send(changed,data,length);
	ipcbus_writer_fini(&w);
}

static int vsock_ipcbus_init(void){
	int r=0;
	mutex_lock_uninterruptible(&vsock_ipcbus_lock);
	if(ready){mutex_unlock(&vsock_ipcbus_lock);return 0;}
	if((r=ipcbus_kproperty_create_lazy(VSOCK_BUS_PATH,"LocalCid",
	   IPCBUS_PROP_READONLY,0444,NULL,vsock_local_cid_read,NULL,
	   &local_cid_prop)))goto out;
	if((r=ipcbus_kproperty_create_lazy(VSOCK_BUS_PATH,"Transport",
	   IPCBUS_PROP_READONLY,0444,NULL,vsock_transport_read,NULL,
	   &transport_prop)))goto out;
	if((r=ipcbus_kproperty_create_lazy(VSOCK_BUS_PATH,"State",
	   IPCBUS_PROP_READONLY,0444,NULL,vsock_state_read,NULL,
	   &state_prop)))goto out;
	if((r=ipcbus_kproperty_create_lazy(VSOCK_BUS_PATH,"Capabilities",
	   IPCBUS_PROP_READONLY,0444,NULL,vsock_capabilities_read,NULL,
	   &capabilities_prop)))goto out;
	if((r=ipcbus_kchannel_create_mode(VSOCK_BUS_PATH,"Changed",0444,
	   &changed)))goto out;
	__atomic_store_n(&ready,true,__ATOMIC_RELEASE);
out:
	if(r){
		ipcbus_kchannel_destroy(changed);changed=NULL;
		ipcbus_kproperty_destroy(capabilities_prop);
		capabilities_prop=NULL;
		ipcbus_kproperty_destroy(state_prop);state_prop=NULL;
		ipcbus_kproperty_destroy(transport_prop);transport_prop=NULL;
		ipcbus_kproperty_destroy(local_cid_prop);local_cid_prop=NULL;
		log_error("vsock ipcbus: %s",strerror(r));
	}
	mutex_unlock(&vsock_ipcbus_lock);
	return r;
}

REGISTER_IPCBUS_NAMESPACE(vsock,VSOCK_BUS_PATH,vsock_ipcbus_init);
