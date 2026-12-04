/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bluetooth-test"
#include<kernel/tests/ipcbus-wait.h>
#include<defines.h>
#include<errno.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/bluetooth/hci_uart.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/tests/selftest.h>
#include"../../ipc/ipcbus/ipcbus-private.h"

static unsigned passed,failed,controls;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

struct script{
	unsigned commands;
	unsigned names;
	char name[HCI_MAX_NAME_LENGTH];
};

static int script_send(struct hci_dev*hdev,const struct sk_buff*skb,void*data){
	struct script*script=data;
	__atomic_add_fetch(&script->commands,1,__ATOMIC_RELAXED);
	uint16_t opcode=bt_get_le16(skb->data);
	uint8_t reply[]={0,42};
	if(opcode==HCI_OP_WRITE_LOCAL_NAME&&skb->len==3+HCI_MAX_NAME_LENGTH){
		memcpy(script->name,skb->data+3,HCI_MAX_NAME_LENGTH);
		script->names++;
		return ENOSYS;
	}
	if(opcode==0xfcfd)return 0;
	if(opcode==0xfcfc)return hci_vhci_cmd_complete(hdev,opcode,0,reply,1);
	if(opcode==0xfcfe){
		int r=hci_vhci_cmd_complete(hdev,0xfcff,1,reply,1);
		return r?:hci_vhci_cmd_complete(hdev,opcode,1,reply,2);
	}
	return ENOSYS;
}

static const struct hci_vhci_ops script_ops={.send=script_send};

static int bus_call(ipcbus_kconn*c,const char*path,const char*method,const bool*argument){
	uint64_t input[8],output[8];
	ipcbus_writer w;
	const void*data=NULL;
	size_t len=0,reply_len=0;
	int status=0,r;
	ipcbus_writer_init(&w,input,sizeof(input));
	if(argument){ipcbus_write_bool(&w,*argument);ipcbus_writer_finish(&w,&data,&len);}
	r=selftest_wait_call(c,path,method,data,len,output,sizeof(output),&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?r:status<0?-status:status;
}

static int name_call(ipcbus_kconn*c,const char*path,const char*name){
	uint64_t input[48],output[8];
	ipcbus_writer w;
	const void*data=NULL;
	size_t len=0,reply_len=0;
	int status=0,r;
	ipcbus_writer_init(&w,input,sizeof(input));
	ipcbus_write_string(&w,name);
	ipcbus_writer_finish(&w,&data,&len);
	r=selftest_wait_call(c,path,"SetLocalName",data,len,output,sizeof(output),
		&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?r:status<0?-status:status;
}

static bool name_written(const struct script*script,const char*name,unsigned names){
	char expected[HCI_MAX_NAME_LENGTH]={0};
	strlcpy(expected,name,sizeof(expected));
	return script->names==names&&!memcmp(script->name,expected,sizeof(expected));
}

static bool bool_property(const char*path,const char*name,bool expected){
	uint64_t data[8];
	size_t len;
	bool value;
	return !ipcbus_kproperty_get(path,name,data,sizeof(data),&len,NULL)&&
		ipcbus_view_bool(ipcbus_view_root(data,len,NULL),&value)&&value==expected;
}

struct observed{
	unsigned le,le_types,classic,monitor;
	bool valid;
};

static uint32_t get_be32(const uint8_t*p){
	return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}

static struct observed drain_events(ipcbus_kconn*c){
	struct observed seen={.valid=true};
	for(unsigned batch=0;batch<64;batch++){
		struct ipcbus_recv_ent entries[16];
		uint32_t handles[16];
		size_t count=0,releases=0,ignored;
		int r=ipcbus_kconn_recv(c,NULL,0,entries,ARRAY_SIZE(entries),0,&count);
		if(r==EAGAIN)break;
		if(r){seen.valid=false;break;}
		if(!count)break;
		for(unsigned i=0;i<count;i++){
			struct ipcbus_recv_ent*e=&entries[i];
			if(e->off!=IPCBUS_OFF_NONE)handles[releases++]=e->handle;
			if(e->type!=IPCBUS_MSG_EVENT)continue;
			ipcbus_view value=ipcbus_kconn_value(c,e);
			if(e->cookie==1){
				const char*transport=ipcbus_view_string(ipcbus_view_get(value,"Transport"),NULL);
				const char*address=ipcbus_view_string(ipcbus_view_get(value,"Address"),NULL);
				int64_t rssi=0;
				seen.valid&=transport&&address&&ipcbus_view_int(ipcbus_view_get(value,"RSSI"),&rssi);
				if(transport&&!strcmp(transport,"le")){
					int64_t type=-1;
					seen.valid&=ipcbus_view_int(ipcbus_view_get(value,"AddressType"),&type)&&type>=0&&type<=1;
					if(type>=0&&type<=1)seen.le_types|=1U<<type;
					seen.le++;
					seen.valid&=address&&!strcmp(address,"11:22:33:44:55:66")&&rssi==-44;
				}else if(transport&&!strcmp(transport,"bredr")){
					seen.classic++;
					seen.valid&=address&&!strcmp(address,"01:02:03:04:05:06")&&rssi==-48;
				}else seen.valid=false;
			}else if(e->cookie==2){
				size_t len;
				const uint8_t*p=ipcbus_view_blob(value,&len);
				seen.monitor++;
				seen.valid&=p&&len>=25&&get_be32(p)==len-24&&get_be32(p+4)==len-24;
				if(p&&len>=25&&p[24]==HCI_COMMAND_PKT)seen.valid&=get_be32(p+8)==2;
				if(p&&len>=25&&p[24]==HCI_EVENT_PKT)seen.valid&=get_be32(p+8)==3;
			}
		}
		if(releases&&ipcbus_kconn_recv(c,handles,releases,NULL,0,0,&ignored))seen.valid=false;
	}
	return seen;
}

static int control_packet(struct hci_dev*hdev,struct sk_buff*skb){
	(void)hdev;
	controls++;
	kfree_skb(skb);
	return 0;
}

static void test_h4(struct hci_dev*hdev){
	const struct h4_recv_pkt packets[]={
		{HCI_EVENT_PKT,2,1,1,257,NULL},
		{HCI_ACLDATA_PKT,4,2,2,HCI_MAX_ACL_SIZE+4,NULL},
		{0xfc,0,0,0,0,control_packet},
	};
	struct h4_recv state={0};
	const uint8_t wire[]={0xfc,4,0xff,3,0xfd,0xfc,0xfe,2,1,0,2,0,0xaa,0xbb};
	uint64_t before=hdev->rx_packets;
	bool good=true;
	controls=0;
	for(unsigned i=0;i<sizeof(wire);i++)
		if(h4_recv_buf(hdev,&state,wire+i,1,packets,ARRAY_SIZE(packets)))good=false;
	flush_work(&hdev->rx_work);
	check(good&&!state.skb&&!state.pkt&&controls==1&&hdev->rx_packets==before+2,
		"fragmented H4 frames preserve control-looking payload bytes");
	const uint8_t oversized[]={2,1,0,1,0x10};
	check(h4_recv_buf(hdev,&state,oversized,sizeof(oversized),packets,ARRAY_SIZE(packets))==EMSGSIZE&&
		!state.skb&&!state.pkt,"H4 rejects oversized ACL packets before allocating their body");
	uint8_t invalid=0x99;
	check(h4_recv_buf(hdev,&state,&invalid,1,packets,ARRAY_SIZE(packets))==EPROTO,"unknown H4 types fail without retaining a partial packet");
	h4_recv_reset(&state);
}

struct command_waiter{
	struct hci_dev*hdev;
	completion entered,done;
	int result;
};

static int command_task(void*arg){
	struct command_waiter*w=arg;
	complete(&w->entered);
	w->result=hci_cmd_sync(w->hdev,HCI_OP_RESET,0,NULL,1000,NULL);
	complete(&w->done);
	return 0;
}

static void test_credit(struct hci_dev*hdev,struct script*script,bool closing){
	struct command_waiter w={.hdev=hdev};
	completion_init(&w.entered,"hci-test-entered");
	completion_init(&w.done,"hci-test-done");
	check(!hci_cmd_sync(hdev,0xfcfc,0,NULL,1000,NULL),"controller can return zero command credits");
	unsigned commands=__atomic_load_n(&script->commands,__ATOMIC_RELAXED);
	task*t=task_create_kernel_ex("hci-credit-test",command_task,&w,TASK_PRIORITY_DEFAULT,false);
	if(!check(t!=NULL,"create a command-credit waiter"))return;
	if(!check(!task_start(t),"start command-credit waiter")){task_free(t);return;}
	check(!selftest_wait_completion(&w.entered)&&wait_for_completion_timeout(&w.done,20)==ETIMEDOUT&&
		__atomic_load_n(&script->commands,__ATOMIC_RELAXED)==commands,"commands wait for controller credits without transmitting early");
	if(closing){
		check(!hci_set_powered(hdev,false),"shutdown cancels a command blocked on zero credits");
		check(!task_join(t,NULL)&&w.result==ENODEV&&script->commands==commands,"shutdown waiter returns without sending or timing out");
		check(!hci_set_powered(hdev,true),"reopen after cancelling a credit waiter");return;
	}
	uint8_t success=0;
	hci_vhci_cmd_complete(hdev,0,1,&success,1);
	check(!task_join(t,NULL)&&!w.result,"new credits release the waiting command");
}

static void test_connections(struct hci_dev*hdev){
	const uint8_t connected[]={0,0x0b,0,6,5,4,3,2,1,1,0};
	const uint8_t disconnected[]={0,0x0b,0,0x13};
	hci_vhci_event(hdev,HCI_EV_CONN_COMPLETE,connected,sizeof(connected));
	flush_work(&hdev->rx_work);
	struct hci_conn*conn=hci_conn_lookup_handle(hdev,0x0b);
	if(!check(conn&&!conn->le&&conn->dst.b[0]==6,"connection completion publishes a referenced ACL link"))return;
	hci_vhci_event(hdev,HCI_EV_DISCONN_COMPLETE,disconnected,sizeof(disconnected));
	flush_work(&hdev->rx_work);
	hci_mgmt_flush(hdev);
	struct hci_conn*gone=hci_conn_lookup_handle(hdev,0x0b);
	check(!gone&&conn->handle==0x0b&&kref_read(&conn->ref)==1,"disconnect removes the handle while an existing reference stays valid");
	hci_conn_put(gone);
	hci_conn_put(conn);
}

static int bluetooth_selftest(void){
	struct script script={0};
	struct hci_dev*hdev=hci_vhci_create(&script_ops,&script);
	struct device parent={0};
	ipcbus_kconn*c=NULL;
	ipcbus_ksub*found=NULL,*monitor=NULL;
	struct hci_conn*held=NULL;
	uint64_t property[32];
	size_t len;
	bool on=true,off=false;
	char path[64],rfkill_path[RFKILL_IPCBUS_PATH_MAX];
	int r;
	passed=failed=0;
	if(!check(hdev!=NULL,"register a virtual HCI controller"))return EIO;

	{
		static const char *const methods[] = {"SetPowered", "Connect"};
		perm_cred cred = {.uid = 0, .caps = 1ULL<<NS_CAP_IPC_OWNER};

		security_subject_capture(NULL,&cred.security);
		for (size_t index = 0; index < ARRAY_SIZE(methods); index++) {
			ipcbus_method *method = NULL;
			int result = ipcbus_call_lookup(hdev->path, methods[index], &cred, &method);

			if (!result) {
				ipcbus_kcall call = {.cred =  &cred};
				int32_t status = 0;

				result = ipcbus_kmethod_invoke(method, &call, &status);
				ipcbus_method_put(method);
				if (!result)
					result = status < 0 ?  -status:0;
			}
			check(result == EACCES, "Bluetooth control requires CAP_NET_ADMIN");
		}
		cred.uid = 1234;
		cred.caps = 1ULL<<NS_CAP_NET_ADMIN;
		ipcbus_method *method = NULL;
		int result = ipcbus_call_lookup(hdev->path, "SetPowered", NULL, &method);

		if (!result) {
			ipcbus_kcall call = {.cred =  &cred};
			int32_t status = 0;

			result = ipcbus_kmethod_invoke(method, &call, &status);
			ipcbus_method_put(method);
			if (!result)
				result = status < 0 ?  -status:0;
		}
		check(result == EINVAL, "non-root CAP_NET_ADMIN reaches Bluetooth validation");
	}
	strlcpy(parent.id,"bluetooth-selftest",sizeof(parent.id));
	parent.bus_instance=12;
	hdev->dev.parent=&parent;
	strlcpy(path,hdev->path,sizeof(path));
	if(!check(!ipcbus_kconn_create(0,&c),"connect to the HCI management bus"))goto done;
	check(!ipcbus_kconn_subscribe(c,hdev->path,"DeviceFound",1,&found)&&
		!ipcbus_kconn_subscribe(c,hdev->path,"Monitor",2,&monitor),"subscribe to discovery and HCI monitor channels");
	r=ipcbus_kproperty_get(hdev->path,"Device",property,sizeof(property),
		&len,NULL);
	const char*device=r?NULL:ipcbus_view_string(ipcbus_view_root(property,
		len,NULL),NULL);
	check(device&&!strcmp(device,"/kernel/device/bluetooth-selftest"),
		"Bluetooth Device links the canonical parent device");
	r=ipcbus_kproperty_get(hdev->path,"Instance",property,sizeof(property),
		&len,NULL);
	int64_t instance=-1;
	check(!r&&ipcbus_view_int(ipcbus_view_root(property,len,NULL),
		&instance)&&instance==(int64_t)hdev->instance,
		"Bluetooth Instance reports its allocation incarnation");
	r=ipcbus_kproperty_get(hdev->path,"Rfkill",property,sizeof(property),
		&len,NULL);
	const char*rfkill=r?NULL:ipcbus_view_string(ipcbus_view_root(property,
		len,NULL),NULL);
	check(rfkill&&!rfkill_ipcbus_path(&hdev->radio,rfkill_path,
		sizeof(rfkill_path))&&!strcmp(rfkill,rfkill_path),
		"Bluetooth Rfkill links the shared per-radio object");
	check(bool_property(hdev->path,"Powered",false),"a registered controller starts powered off");
	if(!check(!bus_call(c,hdev->path,"SetPowered",&on),"power-up finishes only after controller initialization"))goto done;
	check(bool_property(hdev->path,"Powered",true)&&bool_property(hdev->path,"Discovering",false),"controller state is published after command acknowledgements");
	r=ipcbus_kproperty_get(hdev->path,"Address",property,sizeof(property),&len,NULL);
	const char*address=r?NULL:ipcbus_view_string(ipcbus_view_root(property,len,NULL),NULL);
	check(address&&!strcmp(address,"02:00:00:12:34:56"),"Address comes from Read BD_ADDR");
	check(!script.names,"power-up writes no local name before the host sets one");
	check(!name_call(c,hdev->path,"selftest-host")&&name_written(&script,"selftest-host",1),
		"SetLocalName writes the name to a powered controller");
	char long_name[HCI_MAX_NAME_LENGTH+1];
	memset(long_name,'n',HCI_MAX_NAME_LENGTH);
	long_name[HCI_MAX_NAME_LENGTH]=0;
	check(name_call(c,hdev->path,"")==EINVAL&&name_call(c,hdev->path,long_name)==EINVAL&&
		script.names==1,"SetLocalName rejects an empty or overlong name");
	r=ipcbus_kproperty_get(hdev->path,"MonitorHeader",property,sizeof(property),&len,NULL);
	size_t size=0;
	const uint8_t*header=r?NULL:ipcbus_view_blob(ipcbus_view_root(property,len,NULL),&size);
	check(header&&size==16&&!memcmp(header,"btsnoop\0",8)&&get_be32(header+8)==1&&get_be32(header+12)==1002,
		"monitor exposes a valid btsnoop H4 file header");
	check(!bus_call(c,hdev->path,"StartDiscovery",NULL),"start simultaneous LE scan and BR/EDR inquiry");
	flush_work(&hdev->rx_work);
	struct observed seen=drain_events(c);
	if(!seen.valid||seen.le!=2||seen.le_types!=3||seen.classic!=1||!seen.monitor)
		log_error("discovery observations: valid=%u le=%u classic=%u monitor=%u",seen.valid,seen.le,seen.classic,seen.monitor);
	check(seen.valid&&seen.le==2&&seen.le_types==3&&seen.classic==1&&seen.monitor>0,
		"scripted controller reports arrive asynchronously with valid btsnoop records");
	check(bool_property(hdev->path,"Discovering",true),"Discovering reflects acknowledged scanning");
	uint64_t malformed=hdev->malformed,seq=hdev->found_seq;
	const uint8_t bad_report[]={HCI_EV_LE_ADVERTISING_REPORT,2,0};
	hci_vhci_event(hdev,HCI_EV_LE_META,bad_report,sizeof(bad_report));
	flush_work(&hdev->rx_work);
	check(hdev->malformed==malformed+1&&hdev->found_seq==seq,"truncated advertising reports cannot publish partial devices");
	check(!bus_call(c,hdev->path,"StopDiscovery",NULL)&&bool_property(hdev->path,"Discovering",false),"stop waits for both controller procedures to end");
	test_h4(hdev);
	test_connections(hdev);
	struct sk_buff*reply=NULL;
	r=hci_cmd_sync(hdev,0xfcfe,0,NULL,1000,&reply);
	check(!r&&reply&&reply->len==2&&reply->data[1]==42,"an unrelated command completion cannot satisfy the current request");
	kfree_skb(reply);
	test_credit(hdev,&script,false);test_credit(hdev,&script,true);
	check(hci_cmd_sync(hdev,0xfcfd,0,NULL,20,NULL)==ETIMEDOUT,"missing controller responses time out");
	uint8_t success=0;
	hci_vhci_cmd_complete(hdev,0xfcfd,1,&success,1);
	flush_work(&hdev->rx_work);
	check(hci_cmd_sync(hdev,HCI_OP_RESET,0,NULL,20,NULL)==EIO,"late completions cannot revive a timed-out command stream");
	unsigned names=script.names;
	check(!bus_call(c,hdev->path,"SetPowered",&off)&&!bus_call(c,hdev->path,"SetPowered",&on),"power cycling recovers a timed-out controller");
	check(name_written(&script,"selftest-host",names+1),"power-up writes the local name again");
	bdaddr_t peer={{6,5,4,3,2,1}};
	if(!hci_conn_complete(hdev,12,&peer,false))held=hci_conn_lookup_handle(hdev,12);
	check(held!=NULL,"hold an ACL connection across controller removal");
done:
	ipcbus_ksub_destroy(found);
	ipcbus_ksub_destroy(monitor);
	if(c)ipcbus_kconn_destroy(c);
	check(!hci_vhci_destroy(hdev),"unregister drains transport, commands and bus callbacks");
	check(ipcbus_kproperty_get(path,"Device",property,sizeof(property),&len,
		NULL)==ENOENT&&ipcbus_kproperty_get(path,"Rfkill",property,
		sizeof(property),&len,NULL)==ENOENT,
		"Bluetooth removal withdraws the device and rfkill links");
	if(held){
		check(held->handle==12&&!held->hdev->registered&&kref_read(&held->ref)==1,
			"a connection reference pins the removed controller until its final put");
		hci_conn_put(held);
	}
	log_info("Bluetooth host self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(bluetooth,"bluetooth","HCI host and virtual controller",bluetooth_selftest,SELFTEST_DEFAULT);
