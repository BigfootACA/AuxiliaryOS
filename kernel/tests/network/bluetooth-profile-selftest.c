/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bluetooth-profile-test"
#include<kernel/bluetooth/profile.h>
#include<kernel/bluetooth/profile_transport.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/hid.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task-api.h>

static unsigned passed,failed;
static bool check(bool ok,const char*text){if(ok)passed++;else failed++,log_error("FAIL: %s",text);return ok;}

struct profile_call{
	struct hci_conn*conn;
	completion*go;
	completion started,done;
	int result;
};

static int connect_task(void*arg){
	struct profile_call*c=arg;
	complete(&c->started);while(wait_for_completion(c->go)==EINTR);
	c->result=bt_profile_connect(c->conn);complete(&c->done);return 0;
}

static void concurrent_connect(struct hci_conn*conn){
	completion go;completion_init(&go,"profile-create-go");
	struct profile_call calls[2]={0};task*workers[2]={0};
	for(unsigned i=0;i<2;i++){
		calls[i].conn=conn;calls[i].go=&go;calls[i].result=EIO;
		completion_init(&calls[i].started,"profile-create-start");completion_init(&calls[i].done,"profile-create-done");
		workers[i]=task_create_kernel_ex("profile-create-test",connect_task,&calls[i],TASK_PRIORITY_DEFAULT,false);
		if(workers[i]&&task_start(workers[i])){task_free(workers[i]);workers[i]=NULL;}
		check(workers[i]!=NULL,"start concurrent profile creation");
	}
	for(unsigned i=0;i<2;i++)if(workers[i])wait_for_completion(&calls[i].started);
	complete_all(&go);
	for(unsigned i=0;i<2;i++)if(workers[i])while(task_join(workers[i],NULL)==EINTR);
	check((!calls[0].result&&calls[1].result==EALREADY)||(!calls[1].result&&calls[0].result==EALREADY),
		"concurrent profile creation has one owner");
}

struct profile_race{
	struct hci_conn*conn;
	struct l2cap_chan*chan;
	struct l2cap_ops ops;
	const struct l2cap_ops*original;
	completion entered,release,started,done;
	bool finished,callback_done;
	int result;
};
static struct profile_race*active_race;

static void held_receive(struct l2cap_chan*chan,struct sk_buff*skb){
	struct profile_race*r=active_race;
	complete(&r->entered);while(wait_for_completion(&r->release)==EINTR);
	bool stale=__atomic_load_n(&r->finished,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&chan->hcon->profile,__ATOMIC_ACQUIRE)!=chan->data;
	check(!stale,"profile cannot be freed while its admitted callback is held");
	if(stale)kfree_skb(skb);else r->original->recv(chan,skb);
	__atomic_store_n(&r->callback_done,true,__ATOMIC_RELEASE);
}

static int hold_callback(struct hci_conn*conn,void*data){
	struct profile_race*r=data;
	for(struct l2cap_chan*c=conn->l2cap->channels;c;c=c->next)if(c->psm==L2CAP_PSM_HIDP_INTR){
		r->chan=c;kref_get(&c->ref);r->original=c->ops;r->ops=*c->ops;r->ops.recv=held_receive;c->ops=&r->ops;return 0;
	}
	return ENOENT;
}

static int loss_task(void*data){
	struct profile_race*r=data;uint8_t loss[]={0,11,0,0};
	hci_vhci_event(r->conn->hdev,8,loss,sizeof(loss));flush_work(&r->conn->hdev->rx_work);
	complete(&r->started);
	r->result=bt_profile_connect(r->conn);
	__atomic_store_n(&r->finished,true,__ATOMIC_RELEASE);complete(&r->done);return 0;
}
static const uint8_t descriptor[]={
	5,1,9,6,0xa1,1,5,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,
	0x95,1,0x75,8,0x81,1,0x95,5,0x75,1,5,8,0x19,1,0x29,5,0x91,2,0x95,1,0x75,3,
	0x91,1,0x95,6,0x75,8,0x15,0,0x25,0x65,5,7,0x19,0,0x29,0x65,0x81,0,0xc0,
};

struct profile_peer{
	struct hci_dev*hdev;
	uint16_t cid[3];
	uint16_t transport_cid[2];
	unsigned transport_count,transport_rx;
	uint8_t transport_payload[64];
	unsigned protocols,subscriptions,outputs,blob_reads;
	uint8_t led;
	unsigned rejected;
};

static int inject(struct profile_peer*t,unsigned cid,const uint8_t*data,unsigned len){
	uint8_t packet[300];
	if(len>sizeof(packet)-8)return EMSGSIZE;
	bt_put_le16(packet,11|0x2000);bt_put_le16(packet+2,len+4);bt_put_le16(packet+4,len);bt_put_le16(packet+6,cid);
	memcpy(packet+8,data,len);
	return hci_vhci_recv(t->hdev,HCI_ACLDATA_PKT,packet,len+8);
}

static int att_error(struct profile_peer*t,uint8_t op,uint16_t handle,uint8_t error){
	uint8_t data[]={1,op,handle,handle>>8,error};return inject(t,L2CAP_CID_ATT,data,5);
}

static int att_request(struct profile_peer*t,const uint8_t*p,unsigned len){
	uint16_t handle=len>=3?bt_get_le16(p+1):0;
	switch(p[0]){
		case 2:{const uint8_t mtu[]={3,64,0};return inject(t,4,mtu,3);}
		case 0x10:{const uint8_t service[]={0x11,6,1,0,20,0,0x12,0x18};return inject(t,4,service,sizeof(service));}
		case 8:
			if(handle==1){
				const uint8_t chars[]={9,7,2,0,2,3,0,0x4b,0x2a,4,0,0x12,5,0,0x4d,0x2a,
					9,0,8,10,0,0x4d,0x2a,15,0,4,16,0,0x4e,0x2a};
				return inject(t,4,chars,sizeof(chars));
			}
			return att_error(t,p[0],handle,0x0a);
		case 0x0a:
			if(handle==5){const uint8_t report[]={0x0b,0,0,4,0,0,0,0,0};return inject(t,4,report,sizeof(report));}
			if(handle==3){uint8_t map[64]={0x0b};memcpy(map+1,descriptor,sizeof(descriptor));return inject(t,4,map,sizeof(descriptor)+1);}
			if(handle==6){const uint8_t ref[]={0x0b,0,1};return inject(t,4,ref,3);}
			if(handle==11){const uint8_t ref[]={0x0b,0,2};return inject(t,4,ref,3);}
			return att_error(t,p[0],handle,0x0a);
		case 0x0c:t->blob_reads++;return att_error(t,p[0],handle,7);
		case 4:
			if(handle==6){const uint8_t refs[]={5,1,6,0,8,0x29,7,0,2,0x29};return inject(t,4,refs,sizeof(refs));}
			if(handle==11){const uint8_t refs[]={5,1,11,0,8,0x29};return inject(t,4,refs,sizeof(refs));}
			return att_error(t,p[0],handle,0x0a);
		case 0x12:
			if(handle==7)t->subscriptions++;
			else if(handle==10&&len==4){t->outputs++;t->led=p[3];}
			else return EPROTO;
			{uint8_t done=0x13;return inject(t,4,&done,1);}
		case 0x52:if(handle==16&&len==4&&p[3]==1){t->protocols++;return 0;}return EPROTO;
		default:return EPROTO;
	}
}

static int signal_reply(struct profile_peer*t,uint8_t code,uint8_t ident,const uint8_t*data,unsigned len){
	uint8_t packet[40]={code,ident};bt_put_le16(packet+2,len);memcpy(packet+4,data,len);
	return inject(t,1,packet,len+4);
}

static int classic_request(struct profile_peer*t,unsigned cid,const uint8_t*p,unsigned len){
	if(cid==1){
		if(len<4||bt_get_le16(p+2)!=len-4)return EPROTO;
		uint8_t response[8]={0};
		if(p[0]==3&&len==12){
			if(bt_get_le16(p+8)){t->rejected++;return 0;}
			unsigned remote=bt_get_le16(p+6),index=remote==0x81?1:remote==0x82?2:3;
			if(index==3)return EPROTO;
			t->cid[index]=bt_get_le16(p+4);
			uint8_t config[8]={0};bt_put_le16(config,t->cid[index]);config[4]=1;config[5]=2;bt_put_le16(config+6,672);
			return signal_reply(t,4,50+index,config,8);
		}
		if(p[0]==2&&len==8){
			unsigned psm=bt_get_le16(p+4),index=psm==1?0:psm==0x11?1:psm==0x13?2:3;
			if(index==3&&psm!=L2CAP_PSM_AVDTP)return EPROTO;
			uint16_t*saved=&t->cid[index];
			if(psm==L2CAP_PSM_AVDTP){
				if(t->transport_count>=ARRAY_SIZE(t->transport_cid))return EPROTO;
				saved=&t->transport_cid[t->transport_count++];
			}
			*saved=bt_get_le16(p+6);
			bt_put_le16(response,*saved+0x40);bt_put_le16(response+2,*saved);
			int r=signal_reply(t,3,p[1],response,8);
			uint8_t config[8]={0};bt_put_le16(config,*saved);config[4]=1;config[5]=2;bt_put_le16(config+6,672);
			return r?:signal_reply(t,4,50+index,config,8);
		}
		if(p[0]==4&&len>=8){bt_put_le16(response,bt_get_le16(p+4)-0x40);return signal_reply(t,5,p[1],response,6);}
		return 0;
	}
	if(cid==t->cid[0]+0x40){
		if(len<5||p[0]!=6)return EPROTO;
		uint8_t attributes[96]={0x35,0,0x35,0,9,2,6,0x35,0,0x35,0,8,0x22,0x25,sizeof(descriptor)};
		unsigned size=15+sizeof(descriptor);memcpy(attributes+15,descriptor,sizeof(descriptor));
		attributes[1]=size-2;attributes[3]=size-4;attributes[8]=size-9;attributes[10]=size-11;
		uint8_t response[110]={7,p[1],p[2]};response[3]=0;response[4]=size+3;response[5]=0;response[6]=size;
		memcpy(response+7,attributes,size);response[7+size]=0;
		return inject(t,t->cid[0],response,size+8);
	}
	if(cid==t->cid[1]+0x40){
		if(len==2&&p[0]==0x41){const uint8_t report[]={0xa1,0,0,4,0,0,0,0,0};return inject(t,t->cid[1],report,sizeof(report));}
		if(len==1&&p[0]==0x71)t->protocols++;
		else if(len==2&&p[0]==0x52){t->outputs++;t->led=p[1];}
		else return EPROTO;
		uint8_t ok=0;return inject(t,t->cid[1],&ok,1);
	}
	for(unsigned i=0;i<ARRAY_SIZE(t->transport_cid);i++)if(cid==t->transport_cid[i]+0x40){
		if(len>sizeof(t->transport_payload))return EMSGSIZE;
		memcpy(t->transport_payload,p,len);t->transport_rx++;return 0;
	}
	return EPROTO;
}

static int send_packet(struct hci_dev*hdev,const struct sk_buff*skb,void*arg){
	struct profile_peer*t=arg;
	if(hci_skb_pkt_type(skb)!=HCI_ACLDATA_PKT)return ENOSYS;
	if(skb->len<8||bt_get_le16(skb->data+4)!=skb->len-8)return EPROTO;
	unsigned cid=bt_get_le16(skb->data+6);
	int r=cid==4?att_request(t,skb->data+8,skb->len-8):classic_request(t,cid,skb->data+8,skb->len-8);
	uint8_t completed[]={1,11,0,1,0};
	return r?:hci_vhci_event(hdev,0x13,completed,5);
}

static const struct hci_vhci_ops controller={.send=send_packet};
static void drain(struct hci_dev*hdev){for(unsigned i=0;i<32;i++){flush_work(&hdev->acl_work);flush_work(&hdev->rx_work);hci_mgmt_flush(hdev);}}

static int restore_callback(struct hci_conn*conn,void*data){
	struct profile_race*r=data;(void)conn;r->chan->ops=r->original;return 0;
}

static void test_release(struct profile_peer*t,struct hci_conn*conn){
	struct profile_race r={.conn=conn};task*worker=NULL;
	completion_init(&r.entered,"profile-callback-entered");completion_init(&r.release,"profile-callback-release");
	completion_init(&r.started,"profile-loss-started");completion_init(&r.done,"profile-loss-done");
	if(!check(!hci_conn_call(conn,hold_callback,&r),"admit a held HIDP receive callback"))return;
	active_race=&r;
	uint8_t report[]={0xa1,0,0,4,0,0,0,0,0};inject(t,t->cid[2],report,sizeof(report));
	if(!check(!selftest_wait_completion(&r.entered),"receive callback reaches its teardown barrier"))goto done;
	worker=task_create_kernel_ex("profile-release-test",loss_task,&r,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	if(!check(worker!=NULL,"race encryption loss and ConnectProfile with receive"))goto done;
	check(!selftest_wait_completion(&r.started),"encryption loss is queued while receive is held");
	check(wait_for_completion_timeout(&r.done,100)==ETIMEDOUT,"teardown waits for admitted receive callbacks");
	check(__atomic_load_n(&conn->profile,__ATOMIC_ACQUIRE)==r.chan->data,"held callback keeps its private profile alive");
done:
	complete_all(&r.release);
	if(worker)while(task_join(worker,NULL)==EINTR);
	drain(t->hdev);
	if(worker)check(r.callback_done&&r.finished&&r.result==EACCES&&!conn->profile&&conn->closed&&conn->l2cap->closed,
		"release completes before teardown and no second profile is published");
	hci_conn_call(conn,restore_callback,&r);l2cap_chan_put(r.chan);active_race=NULL;
}

static void test_transport(struct profile_peer*t,struct hci_conn*conn,input_dev*input){
	struct file*signal=NULL,*media=NULL,*duplicate=NULL;
	uint8_t packet[]={0x41,0x56,0x44,0x54,0x50};
	uint8_t small[2],full[sizeof(packet)];
	size_t done=0;
	bool authenticated=conn->authenticated,mitm=conn->require_mitm;
	conn->encrypted=false;
	check(bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_SIGNAL,NULL,&duplicate)==EACCES&&duplicate==NULL,
		"profile channels reject an unencrypted ACL");
	conn->encrypted=true;conn->require_mitm=true;conn->authenticated=false;
	check(bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_SIGNAL,NULL,&duplicate)==EACCES&&duplicate==NULL,
		"profile channels enforce the negotiated MITM requirement");
	conn->require_mitm=mitm;conn->authenticated=authenticated;
	check(!bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_SIGNAL,NULL,&signal),
		"open the first restricted profile signal channel");
	check(signal&&bt_profile_channel_count(conn)==1,"one profile channel is owned by the ACL generation");
	check(!bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_MEDIA,NULL,&media)&&
		bt_profile_channel_count(conn)==2,
		"open a second same-PSM media channel without replacing signal");
	check(bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_SIGNAL,NULL,&duplicate)==EBUSY&&
		duplicate==NULL,"a duplicate profile kind cannot steal the existing CID");
	if(signal&&media){
		check(!file_write(signal,packet,sizeof(packet),&done)&&done==sizeof(packet),
			"packet FD writes preserve the profile owner and remote transport");
		drain(t->hdev);
		check(t->transport_rx==1,"profile writes reach the matching remote CID");
		check(!inject(t,t->transport_cid[0],packet,sizeof(packet)),
			"remote profile data enters the signal CID");
		drain(t->hdev);
		done=0;check(file_read(signal,small,sizeof(small),&done)==EMSGSIZE&&done==0,
			"short packet reads fail without consuming an SDU");
		done=0;check(!file_read(signal,full,sizeof(full),&done)&&done==sizeof(packet)&&
			!memcmp(full,packet,sizeof(packet)),"packet reads retain SDU boundaries");
		check(file_read(media,full,sizeof(full),&done)==EACCES,
			"media channels are write-only for future profile encoders");
		uint8_t oversized[673]={0};check(file_write(signal,oversized,sizeof(oversized),&done)==EMSGSIZE,
			"writes above the negotiated OMTU are rejected before ACL queueing");
		uint8_t report[]={0xa1,0,0,0,0,0,0,0,0};
		check(!inject(t,t->cid[2],report,sizeof(report)),"HID release remains admitted beside profile CIDs");
		drain(t->hdev);bt_profile_flush(conn);
		input_event_data released[8];
		(void)input_fetch_events(input,released,ARRAY_SIZE(released));
		report[3]=4;
		check(!inject(t,t->cid[2],report,sizeof(report)),"HID traffic remains admitted beside profile CIDs");
		drain(t->hdev);bt_profile_flush(conn);
		input_event_data events[16];size_t count=input_fetch_events(input,events,ARRAY_SIZE(events));
		bool pressed=false;for(size_t i=0;i<count;i++)if(events[i].type==EV_KEY&&events[i].code==KEY_A&&events[i].value==1)pressed=true;
		check(pressed,"HID input survives concurrent profile channel traffic");
	}
	if(duplicate)file_unref(duplicate);
	if(media)file_unref(media);
	if(signal)file_unref(signal);
	drain(t->hdev);
	check(bt_profile_channel_count(conn)==0,"closing all profile FDs restores the channel baseline");
}

static void test_profile(bool le,bool incoming){
	struct profile_peer*t=zalloc(sizeof(*t));
	struct hci_conn*conn=NULL;input_dev*input=NULL;
	if(!check(t!=NULL,"allocate a remote HID service model"))return;
	t->hdev=hci_vhci_create(&controller,t);
	if(!check(t->hdev&&!hci_set_powered(t->hdev,true),"initialize the HID profile controller"))goto done;
	bdaddr_t addr={{1,2,3,4,5,6}};
	if(!check(!hci_conn_complete(t->hdev,11,&addr,le),"establish a profile link"))goto done;
	conn=hci_conn_lookup_handle(t->hdev,11);
	check(bt_profile_connect(conn)==EACCES,"HID profile activation requires link encryption");
	if(incoming){
		uint8_t request[]={0x11,0,0x81,0};signal_reply(t,2,76,request,4);drain(t->hdev);
		check(t->rejected==1&&!conn->profile,"unencrypted incoming HIDP cannot allocate a profile");
	}
	conn->encrypted=true;
	if(le){
		struct file*transport=NULL;
		check(bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_SIGNAL,NULL,&transport)==EOPNOTSUPP&&
			!transport,"LE links cannot claim the classic profile transport");
	}
	if(incoming){
		uint8_t request[]={0x11,0,0x81,0};
		check(!signal_reply(t,2,77,request,4),"peripheral initiates the HID control channel");
		request[0]=0x13;request[2]=0x82;
		check(!signal_reply(t,2,78,request,4),"peripheral initiates the HID interrupt channel");
	}else if(!le)concurrent_connect(conn);
	else check(!bt_profile_connect(conn),"start the remote HID profile discovery");
	drain(t->hdev);
	if(!check(bt_profile_ready(conn),le?"HoG discovers service, long report map, references and CCCD":"SDP retrieves the HID descriptor and both HIDP channels negotiate"))goto done;
	check(t->protocols==1&&(!le||(t->subscriptions==1&&t->blob_reads==1)),"report protocol and notification subscription are configured");
	if(incoming){
		uint8_t request[]={0x11,0,0x91,0};signal_reply(t,2,79,request,4);drain(t->hdev);
		check(t->rejected==2&&bt_profile_ready(conn),"duplicate HIDP control channels cannot replace the active input transport");
	}
	input=input_find_device("Bluetooth HID");
	if(input&&input_device_get(input))input=NULL;
	if(!check(input&&input->id.bustype==BUS_BLUETOOTH,"the remote service registers a native Bluetooth input device"))goto done;
	uint8_t report[11]={0};
	if(le){report[0]=0x1b;report[1]=5;report[5]=4;inject(t,4,report,11);}
	else{report[0]=0xa1;report[3]=4;inject(t,t->cid[2],report,9);}
	drain(t->hdev);
	bt_profile_flush(conn);
	input_event_data events[16];size_t count=input_fetch_events(input,events,ARRAY_SIZE(events));bool pressed=false;
	for(size_t i=0;i<count;i++)if(events[i].type==EV_KEY&&events[i].code==KEY_A&&events[i].value==1)pressed=true;
	check(pressed,"HIDP or HoG input creates a native A-key press");
	check(!input->output_event(input,EV_LED,LED_CAPSL,1)&&t->outputs==1&&(t->led&2),
		"native LED changes reach the remote report endpoint");
	uint8_t current[9]={0};size_t actual=0;
	check(!hid_raw_request(input_get_drvdata(input),0,current,sizeof(current),0,true,&actual)&&actual==9&&current[3]==4,
		"HID report reads return the remote payload with exactly one report-number slot");
	if(!le&&!incoming)test_transport(t,conn,input);
	if(!le&&!incoming){input_device_put(input);input=NULL;test_release(t,conn);}
done:
	if(input)input_device_put(input);
	hci_conn_put(conn);
	if(t->hdev)check(!hci_vhci_destroy(t->hdev),"disconnect tears down profile channels, input and HID transactions");
	free(t);
}

static int profile_selftest(void){
	passed=failed=0;
	const uint8_t good[]={0x35,12,9,2,6,0x35,7,0x35,5,8,0x22,0x25,1,0xaa};
	const uint8_t*out;unsigned size;
	check(!bt_sdp_hid_descriptor(good,sizeof(good),&out,&size)&&size==1&&out[0]==0xaa,"SDP parses a nested HID report descriptor attribute");
	check(bt_sdp_hid_descriptor(good,sizeof(good)-1,&out,&size)==EPROTO,"truncated SDP elements cannot expose partial descriptors");
	test_profile(false,false);test_profile(true,false);test_profile(false,true);
	log_info("Bluetooth HID profiles self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(bluetooth_profile,"bluetooth-profile","Bluetooth SDP HIDP and HoG",profile_selftest,SELFTEST_DEFAULT);
