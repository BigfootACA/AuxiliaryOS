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
#include"../../ipc/ipcbus/ipcbus-private.h"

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

static uint64_t open_profile_caps;
static int64_t open_profile_ruid=-1;

static int open_profile_call(struct hci_conn*conn,ipcbus_kconn*bus,
		const char*kind,uint64_t serial,uid_t uid,uint8_t role,file**out){
	uint64_t request[32],reply[64];
	const void*data=NULL;
	size_t length=0;
	ipcbus_writer writer;
	ipcbus_method*method=NULL;
	ipcbus_kread read={0};
	ipcbus_kcall call={0};
	perm_cred cred={.uid=uid,.gid=0};
	task*t=task_current();
	ipcbus_sender who={.role=role,.ruid=open_profile_ruid<0?uid:(uid_t)open_profile_ruid,.uid=uid,.caps=open_profile_caps,.gid=0,.bus=bus?bus->id:0};
	int32_t status=0;
	int r;
	if(out)*out=NULL;
	if(!conn||!bus||!kind||!out)return EINVAL;
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"Handle");ipcbus_write_int(&writer,conn->handle);
	ipcbus_write_key(&writer,"Connection");ipcbus_write_int(&writer,serial);
	ipcbus_write_key(&writer,"Kind");ipcbus_write_string(&writer,kind);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_call_lookup(conn->hdev->path,"OpenProfileChannel",NULL,&method);
	if(!r){
		if(t){who.pid=t->pid;who.tgid=t->tgid;who.sid=t->sid;
			read=(ipcbus_kread){.uid=uid,.gid=0,.pid=t->pid,.tgid=t->tgid,
				.bus=bus->id,.kernel=false};}
		call=(ipcbus_kcall){.req=data,.req_len=length,.kreply=reply,
			.cap=sizeof(reply),.caller=(ipcbus_conn*)bus,.cred=&cred,
			.read=&read,.who=who};
		r=ipcbus_kmethod_invoke(method,&call,&status);
	}
	if(method)ipcbus_method_put(method);
	ipcbus_writer_fini(&writer);
	if(!r)r=status<0?-status:status;
	if(!r&&call.reply_nfiles==1){
		*out=call.reply_files[0];call.reply_files[0]=NULL;call.reply_nfiles=0;
	}else if(call.reply_nfiles){
		ipcbus_files_put(call.reply_files,call.reply_nfiles);call.reply_nfiles=0;
	}
	return r;
}

struct foreign_profile_io{
	file*file;
	int write_result,read_result;
	size_t writes,reads;
};

static int foreign_profile_write(void*data){
	struct foreign_profile_io*io=data;
	uint8_t packet[]={0x46,0x4f,0x52,0x45,0x49,0x47,0x4e};
	io->write_result=file_write(io->file,packet,sizeof(packet),&io->writes);
	uint8_t payload[16];
	io->read_result=file_read(io->file,payload,sizeof(payload),&io->reads);
	file_unref(io->file);io->file=NULL;
	return 0;
}

struct profile_admit_race{
	struct hci_conn*conn;
	completion entered,release,done;
};

static struct profile_admit_race*active_admit_race;

static void pause_profile_admit(struct hci_conn*conn){
	struct profile_admit_race*r=active_admit_race;
	if(!r||r->conn!=conn)return;
	complete(&r->entered);
	while(wait_for_completion(&r->release)==EINTR);
}

struct profile_open_worker{
	struct hci_conn*conn;
	ipcbus_kconn*bus;
	struct file*file;
	int result;
};

static int profile_open_task(void*data){
	struct profile_open_worker*w=data;
	task*t=task_current();
	if(t){t->aux_role=AUX_ROLE_SERVICE;strlcpy(t->aux_role_unit,"bluetoothd",sizeof(t->aux_role_unit));}
	w->result=open_profile_call(w->conn,w->bus,"signal",w->conn->serial,0,AUX_ROLE_SERVICE,&w->file);
	return 0;
}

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

static void test_admission_race(struct profile_peer*t,struct hci_conn*unused){
	ipcbus_kconn*bus=NULL;
	struct hci_conn*conn=NULL;
	bdaddr_t addr={{7,6,5,4,3,2}};
	struct profile_open_worker worker={.result=EIO};
	struct profile_admit_race race={0};
	task*thread=NULL;
	(void)unused;
	if(!check(!hci_conn_complete(t->hdev,12,&addr,false),
		"establish an independent ACL generation for the admission race"))return;
	conn=hci_conn_lookup_handle(t->hdev,12);
	if(!check(conn!=NULL,"lookup the independent admission-race ACL"))goto done;
	conn->encrypted=true;worker.conn=conn;race.conn=conn;
	completion_init(&race.entered,"profile-admit-entered");
	completion_init(&race.release,"profile-admit-release");
	completion_init(&race.done,"profile-admit-done");
	if(!check(!ipcbus_kconn_create(0,&bus),"create a bus for the profile admission race"))goto done;
	worker.bus=bus;active_admit_race=&race;
	bt_profile_channel_test_set_hook(pause_profile_admit);
	thread=task_create_kernel_ex("profile-admit-open",profile_open_task,&worker,
		TASK_PRIORITY_DEFAULT,false);
	if(thread&&task_start(thread)){task_free(thread);thread=NULL;}
	if(!check(thread!=NULL,"start the OpenProfileChannel admission race"))goto done;
	if(!check(!selftest_wait_completion(&race.entered),
		"pause OpenProfileChannel after owner binding before publication"))goto done;
	uint8_t loss[]={0,conn->handle,conn->handle>>8,0};
	hci_vhci_event(t->hdev,8,loss,sizeof(loss));
	flush_work(&t->hdev->rx_work);hci_mgmt_flush(t->hdev);
	complete_all(&race.release);
	while(task_join(thread,NULL)==EINTR){}
	thread=NULL;
	drain(t->hdev);
	check((worker.result==EACCES||worker.result==ECONNRESET||worker.result==ENOTCONN)&&
		!worker.file&&!bt_profile_channel_count(conn),
		"security loss closes an admission paused before profile publication");
done:
	complete_all(&race.release);
	if(thread)while(task_join(thread,NULL)==EINTR);
	bt_profile_channel_test_set_hook(NULL);active_admit_race=NULL;
	if(worker.file)file_unref(worker.file);
	if(bus)ipcbus_kconn_destroy(bus);
	if(conn){
		if(!conn->closed){hci_conn_del(t->hdev,conn->handle);drain(t->hdev);}
		hci_conn_put(conn);
	}
}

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
	struct file*signal=NULL,*media=NULL,*duplicate=NULL,*ownerless=NULL;
	ipcbus_kconn*bus=NULL;
	task*self=task_current();
	uint8_t saved_role=self?self->aux_role:AUX_ROLE_NONE;
	uid_t saved_euid=self?self->euid:0;
	char saved_unit[64]={0};
	uint8_t packet[]={0x41,0x56,0x44,0x54,0x50};
	uint8_t small[2],full[sizeof(packet)];
	size_t done=0;
	bool authenticated=conn->authenticated,mitm=conn->require_mitm;
	if(self)strlcpy(saved_unit,self->aux_role_unit,sizeof(saved_unit));
	check(!ipcbus_kconn_create(0,&bus),"create the profile owner bus");
	if(self){self->euid=0;self->aux_role=AUX_ROLE_SERVICE;
		strlcpy(self->aux_role_unit,"bluetoothd",sizeof(self->aux_role_unit));}
	conn->encrypted=true;conn->require_mitm=false;
	check(bt_profile_channel_open(conn,BT_PROFILE_CHANNEL_SIGNAL,NULL,&duplicate)==EACCES&&
		!duplicate,"owner==NULL profile opens are rejected");
	if(duplicate){file_unref(duplicate);duplicate=NULL;drain(t->hdev);}
	conn->encrypted=false;
	check(open_profile_call(conn,bus,"signal",conn->serial,0,AUX_ROLE_SERVICE,&duplicate)==EACCES&&duplicate==NULL,
		"profile channels reject an unencrypted ACL");
	conn->encrypted=true;conn->require_mitm=true;conn->authenticated=false;
	check(open_profile_call(conn,bus,"signal",conn->serial,0,AUX_ROLE_SERVICE,&duplicate)==EACCES&&duplicate==NULL,
		"profile channels enforce the negotiated MITM requirement");
	conn->require_mitm=mitm;conn->authenticated=authenticated;
	check(open_profile_call(conn,bus,"signal",conn->serial,1000,AUX_ROLE_SERVICE,&duplicate)==EACCES&&
		!duplicate,"OpenProfileChannel rejects a non-root owner");
	check(open_profile_call(conn,bus,"signal",conn->serial,0,AUX_ROLE_NONE,&duplicate)==EACCES&&
		!duplicate,"OpenProfileChannel rejects a non-service owner");
	/* Full root admin joins the service rule; nobody else does. */
	{
		file*admin=NULL;
		/* A stale serial gets past authorization to ENOTCONN, never to a channel. */
		open_profile_caps=NS_CAP_FULL;
		check(open_profile_call(conn,bus,"media",conn->serial+1,0,AUX_ROLE_ADMIN,&admin)==ENOTCONN&&!admin,
			"OpenProfileChannel admits admin root with CAP_SYS_ADMIN");
		check(open_profile_call(conn,bus,"media",conn->serial+1,0,AUX_ROLE_NONE,&admin)==EACCES&&!admin,
			"OpenProfileChannel refuses root without the admin role");
		open_profile_caps=NS_CAP_FULL&~(1ULL<<NS_CAP_SYS_ADMIN);
		check(open_profile_call(conn,bus,"media",conn->serial+1,0,AUX_ROLE_ADMIN,&admin)==EACCES&&!admin,
			"OpenProfileChannel refuses admin without CAP_SYS_ADMIN");
		open_profile_caps=NS_CAP_FULL;
		check(open_profile_call(conn,bus,"media",conn->serial+1,1000,AUX_ROLE_ADMIN,&admin)==EACCES&&!admin,
			"OpenProfileChannel refuses a non-root admin shell");
		open_profile_ruid=2000;
		check(open_profile_call(conn,bus,"media",conn->serial+1,0,AUX_ROLE_ADMIN,&admin)==EACCES&&!admin,
			"OpenProfileChannel refuses admin whose real uid is not root");
		open_profile_ruid=-1;
		open_profile_caps=0;
	}
	if(self)strlcpy(self->aux_role_unit,"not-bluetoothd",sizeof(self->aux_role_unit));
	check(open_profile_call(conn,bus,"signal",conn->serial,0,AUX_ROLE_SERVICE,&duplicate)==EACCES&&
		!duplicate,"OpenProfileChannel rejects a non-bluetoothd service unit");
	if(self)strlcpy(self->aux_role_unit,"bluetoothd",sizeof(self->aux_role_unit));
	check(open_profile_call(conn,bus,"signal",conn->serial+1,0,AUX_ROLE_SERVICE,&duplicate)==ENOTCONN&&
		!duplicate,"OpenProfileChannel rejects a stale connection serial");
	check(!open_profile_call(conn,bus,"signal",conn->serial,0,AUX_ROLE_SERVICE,&signal),
		"OpenProfileChannel returns the first owner-bound signal FD");
	check(signal&&bt_profile_channel_count(conn)==1,"one profile channel is owned by the ACL generation");
	check(!open_profile_call(conn,bus,"sdp",conn->serial,0,AUX_ROLE_SERVICE,&ownerless),
		"open an owner-bound SDP FD for owner lease checks");
	bt_profile_channel_test_clear_owner(ownerless);
	uint8_t owner_packet[]={0x4e,0x4f,0x42,0x55,0x53};
	size_t owner_writes=0;
	check(file_write(ownerless,owner_packet,sizeof(owner_packet),&owner_writes)==EACCES&&
		owner_writes==0,"profile FD with no owner bus rejects owner I/O");
	struct foreign_profile_io owner_io={.file=file_ref(ownerless),.write_result=EIO,.read_result=EIO};
	task*owner_foreign=task_create_kernel_ex("profile-owner-identity",foreign_profile_write,
		&owner_io,TASK_PRIORITY_DEFAULT,false);
	if(owner_foreign&&task_start(owner_foreign)){task_free(owner_foreign);owner_foreign=NULL;}
	check(owner_foreign!=NULL,"start a foreign task for owner identity checks");
	if(owner_foreign)while(task_join(owner_foreign,NULL)==EINTR);
	else if(owner_io.file){file_unref(owner_io.file);owner_io.file=NULL;}
	check(owner_io.write_result==EACCES&&owner_io.writes==0&&
		owner_io.read_result==EACCES&&owner_io.reads==0,
		"euid/tgid/unit mismatches reject a profile FD");
	if(ownerless)file_unref(ownerless);
	drain(t->hdev);
	check(!open_profile_call(conn,bus,"media",conn->serial,0,AUX_ROLE_SERVICE,&media)&&
		bt_profile_channel_count(conn)==2,
		"open a second same-PSM media channel without replacing signal");
	check(open_profile_call(conn,bus,"signal",conn->serial,0,AUX_ROLE_SERVICE,&duplicate)==EBUSY&&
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
	struct foreign_profile_io io={.file=file_ref(signal),.write_result=EIO,.read_result=EIO};
		task*foreign=task_create_kernel_ex("profile-forwarded-fd",foreign_profile_write,&io,
			TASK_PRIORITY_DEFAULT,false);
		if(foreign&&task_start(foreign)){task_free(foreign);foreign=NULL;}
		check(foreign!=NULL,"start a foreign task holding a forwarded profile FD");
		if(foreign)while(task_join(foreign,NULL)==EINTR);
		else if(io.file){file_unref(io.file);io.file=NULL;}
		check(io.write_result==EACCES&&io.writes==0&&io.read_result==EACCES&&io.reads==0,
			"a forwarded profile FD rejects another task's read and write");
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
	drain(t->hdev);
	check(bt_profile_channel_count(conn)==(signal?1U:0U),
		"closing the media FD leaves only the held signal FD");
	if(bus){
		uint8_t after_bus[]={0x42};
		ipcbus_kconn_destroy(bus);bus=NULL;drain(t->hdev);
		check(signal==NULL||file_write(signal,after_bus,sizeof(after_bus),&done)==ECONNRESET,
			"a bus disconnect revokes profile FD writes");
		check(signal==NULL||file_read(signal,full,sizeof(full),&done)==ECONNRESET,
			"a bus disconnect revokes profile FD reads");
		check(bt_profile_channel_count(conn)==1,"bus death revokes but retains the held signal file");
	}
	if(signal)file_unref(signal);
	if(!bus)check(!bt_profile_channel_count(conn),"closing all profile FDs restores the channel baseline");
	{
		ipcbus_kconn*failed_bus=NULL;
		struct file*failed=NULL;
		unsigned live=bt_profile_channel_test_live();
		unsigned releases=bt_profile_channel_test_releases();
		unsigned bad_put=bt_profile_channel_test_bad_put();
		log_info("failure-injected OpenProfileChannel L2CAP connect case begins");
		if(check(!ipcbus_kconn_create(0,&failed_bus),
			"create an owner bus for the failed L2CAP admission")){
			l2cap_chan_test_fail_next_connect(ENOBUFS);
			int r=open_profile_call(conn,failed_bus,"signal",conn->serial,0,
				AUX_ROLE_SERVICE,&failed);
			check(r==ENOBUFS&&!failed,
				"a failed L2CAP connect rejects OpenProfileChannel without a file");
			check(!bt_profile_channel_count(conn),
				"a failed L2CAP connect removes the unpublished profile slot");
			check(bt_profile_channel_test_live()==live&&
				bt_profile_channel_test_releases()==releases+1&&
				bt_profile_channel_test_bad_put()==bad_put,
				"a failed L2CAP connect releases once without a second profile put");
		}
		if(failed)file_unref(failed);
		if(failed_bus)ipcbus_kconn_destroy(failed_bus);
	}
	if(self){self->euid=saved_euid;self->aux_role=saved_role;
		strlcpy(self->aux_role_unit,saved_unit,sizeof(self->aux_role_unit));}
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
	if(!le&&!incoming){
		input_device_put(input);input=NULL;
		test_admission_race(t,conn);
		test_release(t,conn);
	}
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
	bt_profile_channel_test_reap();
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(bluetooth_profile,"bluetooth-profile","Bluetooth SDP HIDP and HoG",profile_selftest,SELFTEST_DEFAULT);
