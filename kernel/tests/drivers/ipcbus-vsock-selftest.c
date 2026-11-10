/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-vsock-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<vm_sockets.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/net/vsock.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>

static unsigned passed,failed;
static uint8_t property_value[4096];
static uint32_t mock_cid=12;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get("/kernel/network/vsock",name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int recv_event(ipcbus_kconn*conn,int64_t*sequence,int64_t*local_cid,
	bool*online){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<4;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		r=!ipcbus_view_int(ipcbus_view_get(view,"sequence"),sequence)||
		   !ipcbus_view_int(ipcbus_view_get(view,"local_cid"),local_cid)||
		   !ipcbus_view_bool(ipcbus_view_get(view,"online"),online)?
			EBADMSG:0;
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

static uint32_t mock_local_cid(void){return mock_cid;}
static int mock_connect(vsock_transport_endpoint*endpoint){
	(void)endpoint;return 0;
}
static int mock_send(vsock_transport_endpoint*endpoint,const void*data,
	size_t length,uint32_t flags,bool reserved){
	(void)endpoint;(void)data;(void)length;(void)flags;(void)reserved;
	return 0;
}
static int mock_shutdown(vsock_transport_endpoint*endpoint,int how){
	(void)endpoint;(void)how;return 0;
}

static const vsock_transport_ops mock_ops={
	.name="selftest",
	.get_local_cid=mock_local_cid,
	.connect=mock_connect,
	.send=mock_send,
	.shutdown=mock_shutdown,
	.max_payload=4096,
};

static int vsock_selftest(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_view value;
	file*fo=NULL;
	mm_struct*mm=NULL;
	uintn_t base=0x40000000;
	intn_t result=0;
	uint32_t cid=0;
	int64_t sequence=0,local_cid=0;
	bool online=false;
	int cleanup=0;
	passed=failed=0;
	conn=ipcbus_kconn_create(0,&conn)?NULL:conn;
	if(!check(conn,"create a bus connection"))goto out;
	if(!check(!get("LocalCid",&value),"read LocalCid before registration"))
		goto out;
	check(ipcbus_view_int(value,&local_cid)&&local_cid==(int64_t)VMADDR_CID_ANY,
		"LocalCid defaults to VMADDR_CID_ANY");
	if(!check(!get("Transport",&value),"read Transport before registration"))
		goto out;
	check(!strcmp(ipcbus_view_string(value,NULL),"none"),
		"Transport is none without a provider");
	if(!check(!ipcbus_kconn_subscribe(conn,"/kernel/network/vsock",
	   "Changed",0,&subscription),"subscribe to transport changes"))goto out;
	if(!check(!vsock_transport_register(&mock_ops),
	   "register the synthetic transport"))goto out;
	cleanup=1;
	{
		int64_t number;
		check(!recv_event(conn,&sequence,&local_cid,&online)&&online&&
			local_cid==12,"provider registration notifies online state");
		check(!get("State",&value)&&
			ipcbus_view_int(ipcbus_view_get(value,"generation"),&number)&&
			number>=2,"State reports the change generation");
	}
	check(!get("LocalCid",&value)&&ipcbus_view_int(value,&local_cid)&&
		local_cid==12,"LocalCid reads the provider CID");
	check(!get("Transport",&value)&&
		!strcmp(ipcbus_view_string(value,NULL),"selftest"),
		"Transport names the registered provider");
	check(!get("Capabilities",&value)&&
		ipcbus_view_int(ipcbus_view_get(value,"max_payload_bytes"),
		&local_cid)&&local_cid==4096,"Capabilities reports the payload limit");
	mock_cid=34;
	check(!vsock_transport_reset(&mock_ops,ECONNRESET),
		"reset the synthetic transport");
	check(!recv_event(conn,&sequence,&local_cid,&online)&&online&&
		local_cid==34,"a transport reset publishes the new CID");
	if(!check((mm=mm_new())!=NULL,"allocate a user address space"))goto out;
	if(!check(!mm_map_area(mm,base,4096,VM_READ|VM_WRITE,
	   VM_PRIVATE|VM_ANON,NULL,0),"map the ioctl argument"))goto out;
	if(!check(!file_open(NULL,&fo,"/dev/vsock",FILE_READ),
	   "open /dev/vsock"))goto out;
	if(!check(!file_ioctl(fo,IOCTL_VM_SOCKETS_GET_LOCAL_CID,base,mm,&result)&&
	   !mm_copy_from_user(mm,&cid,base,sizeof(cid)),
	   "issue GET_LOCAL_CID"))goto out;
	check(cid==34,"/dev/vsock reports the same CID provider");
	check(!vsock_transport_unregister(&mock_ops),
		"unregister the synthetic transport");
	cleanup=0;
	check(!recv_event(conn,&sequence,&local_cid,&online)&&!online,
		"provider removal notifies offline state");
	check(!get("LocalCid",&value)&&ipcbus_view_int(value,&local_cid)&&
		local_cid==(int64_t)VMADDR_CID_ANY,
		"removal restores VMADDR_CID_ANY");
	check(!get("Transport",&value)&&
		!strcmp(ipcbus_view_string(value,NULL),"none"),
		"removal clears the transport name");
out:
	if(cleanup)(void)vsock_transport_unregister(&mock_ops);
	if(fo)file_unref(fo);
	if(mm)mm_unref(mm);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	log_info("IPCBUS vsock self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_vsock_state,"ipcbus-vsock",
	"IPCBUS vsock CID and transport state",vsock_selftest,SELFTEST_DEFAULT);
