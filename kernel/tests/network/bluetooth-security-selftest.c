/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bt-security-test"
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/bluetooth/profile.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

struct security_test{
	struct hci_dev*hdev;
	ipcbus_kconn*bus;
	ipcbus_ksub*events,*keys;
	bdaddr_t addr;
	uint64_t expected;
	unsigned key_reply,key_negative,encrypt,disconnect,io_reply,io_negative,auth,acl,size_reads;
	unsigned paired,encrypted,new_keys,pair_errors,prompts,payloads;
	unsigned submitted,confirm_replies,reject_replies;
	completion send_entered,send_release;
	uint8_t auth_type;
	bool wrong_target,disconnect_first,hold_send,bad_submit;
};
static unsigned passed,failed;
static struct security_test*receiver;
static bool check(bool good,const char*text){if(good)passed++;else failed++,log_error("FAIL: %s",text);return good;}

static int send_packet(struct hci_dev*hdev,const struct sk_buff*skb,void*data){
	struct security_test*t=data;uint8_t ok=0;
	bool held=t->hold_send;
	if(held){
		complete(&t->send_entered);while(wait_for_completion(&t->send_release)==EINTR);
		uint16_t handle=hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT?bt_get_le16(skb->data)&0x0fff:bt_get_le16(skb->data+3);
		struct hci_conn*c=hci_conn_lookup_handle(hdev,handle);
		t->bad_submit=!c||c->serial!=t->expected;t->submitted++;t->hold_send=false;hci_conn_put(c);
	}
	if(hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT){
		t->acl++;
		if(held)return 0;
		uint16_t handle=bt_get_le16(skb->data)&0x0fff;
		uint8_t credits[]={1,handle,handle>>8,1,0};
		return hci_vhci_event(hdev,0x13,credits,sizeof(credits));
	}
	uint16_t op=bt_get_le16(skb->data);
	switch(op){
		case 0x0411:t->auth++;break;
		case 0x040b:t->key_reply++;break;
		case 0x040c:t->key_negative++;break;
		case 0x0413:t->encrypt++;break;
		case HCI_OP_DISCONNECT:
			t->disconnect++;
			if(t->disconnect_first){
				uint8_t event[]={0,skb->data[3],skb->data[4],0x13};
				int r=hci_vhci_event(hdev,HCI_EV_DISCONN_COMPLETE,event,sizeof(event));
				if(r)return r;
			}
			break;
		case 0x042b:t->io_reply++;t->auth_type=skb->data[11];break;
		case 0x0434:t->io_negative++;break;
		case 0x1408:t->size_reads++;return ENOSYS;
		case 0x042c:case 0x042e:t->confirm_replies++;break;
		case 0x042d:case 0x042f:
			{
				t->reject_replies++;uint8_t event[7]={5};memcpy(event+1,&t->addr,6);
				int r=hci_vhci_event(hdev,0x36,event,sizeof(event));if(r)return r;break;
			}
		default:return ENOSYS;
	}
	return hci_vhci_cmd_complete(hdev,op,1,&ok,1);
}
static const struct hci_vhci_ops controller={.send=send_packet};

static void drain(struct security_test*t){
	for(unsigned i=0;i<12;i++){
		flush_work(&t->hdev->rx_work);hci_mgmt_flush(t->hdev);flush_work(&t->hdev->acl_work);
	}
}

static void receive_events(struct security_test*t){
	for(unsigned batch=0;batch<32;batch++){
		struct ipcbus_recv_ent entries[16];uint32_t handles[16];size_t count=0,releases=0,ignored;
		int r=ipcbus_kconn_recv(t->bus,NULL,0,entries,ARRAY_SIZE(entries),0,&count);
		if(r==EAGAIN||(!r&&!count))break;
		if(!check(!r,"receive security notifications"))break;
		for(unsigned i=0;i<count;i++){
			struct ipcbus_recv_ent*e=&entries[i];
			if(e->off!=IPCBUS_OFF_NONE)handles[releases++]=e->handle;
			if(e->type!=IPCBUS_MSG_EVENT)continue;
			if(e->cookie==2){t->new_keys++;continue;}
			ipcbus_view v=ipcbus_kconn_value(t->bus,e);
			const char*name=ipcbus_view_string(ipcbus_view_get(v,"Event"),NULL);
			int64_t status=-1,value=0,serial=0;bool le=false;
			ipcbus_view_int(ipcbus_view_get(v,"Status"),&status);
			ipcbus_view_int(ipcbus_view_get(v,"Value"),&value);
			ipcbus_view_int(ipcbus_view_get(v,"Connection"),&serial);
			ipcbus_view_bool(ipcbus_view_get(v,"LE"),&le);
			if(!name)continue;
			bool security=!strcmp(name,"PairComplete")||!strcmp(name,"Encrypted")||
				!strcmp(name,"UserConfirmRequest")||!strcmp(name,"UserPasskeyRequest")||!strcmp(name,"PasskeyNotify");
			if(security&&t->expected&&(le||(uint64_t)serial!=t->expected))t->wrong_target=true;
			if(!strcmp(name,"PairComplete")){if(!status)t->paired++;else t->pair_errors++;}
			if(!strcmp(name,"Encrypted")&&!status&&value)t->encrypted++;
			if(!strcmp(name,"UserConfirmRequest")||!strcmp(name,"UserPasskeyRequest"))t->prompts++;
		}
		if(releases)check(!ipcbus_kconn_recv(t->bus,handles,releases,NULL,0,0,&ignored),"release security notification buffers");
	}
}

static struct security_test*create(void){
	struct security_test*t=zalloc(sizeof(*t));
	if(!check(t!=NULL,"allocate security controller"))return NULL;
	completion_init(&t->send_entered,"security-send-entered");completion_init(&t->send_release,"security-send-release");
	t->addr=(bdaddr_t){{6,5,4,3,2,1}};t->hdev=hci_vhci_create(&controller,t);
	if(!check(t->hdev&&!hci_set_powered(t->hdev,true),"power security controller"))return t;
	check(!ipcbus_kconn_create(0,&t->bus)&&
		!ipcbus_kconn_subscribe(t->bus,t->hdev->path,"Events",1,&t->events)&&
		!ipcbus_kconn_subscribe(t->bus,t->hdev->path,"NewKey",2,&t->keys),"observe pairing and key events");
	return t;
}

static void destroy(struct security_test*t){
	if(!t)return;
	if(t->keys)ipcbus_ksub_destroy(t->keys);
	if(t->events)ipcbus_ksub_destroy(t->events);
	if(t->bus)ipcbus_kconn_destroy(t->bus);
	if(t->hdev)check(!hci_vhci_destroy(t->hdev),"release security controller and queued connection references");
	free(t);
}

static int call(struct security_test*t,const char*method,ipcbus_writer*w){
	uint64_t reply[8];const void*data=NULL;size_t len=0,outlen=0;int status=0;
	int r=w?ipcbus_writer_finish(w,&data,&len):0;
	if(!r)r=selftest_wait_call(t->bus,t->hdev->path,method,data,len,reply,sizeof(reply),&outlen,&status,0);
	return r?:status<0?-status:status;
}

static void identity(ipcbus_writer*w,struct hci_conn*conn){
	ipcbus_write_key(w,"Handle");ipcbus_write_int(w,conn->handle);
	ipcbus_write_key(w,"Connection");ipcbus_write_int(w,conn->serial);
}

static int pair(struct security_test*t,struct hci_conn*conn,bool mitm){
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	identity(&w,conn);
	ipcbus_write_key(&w,"MITM");ipcbus_write_bool(&w,mitm);ipcbus_write_map_end(&w);
	int r=call(t,"Pair",&w);ipcbus_writer_fini(&w);return r;
}

static int confirm(struct security_test*t,struct hci_conn*conn,bool accept,uint32_t passkey){
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	identity(&w,conn);
	ipcbus_write_key(&w,"Accept");ipcbus_write_bool(&w,accept);
	ipcbus_write_key(&w,"Passkey");ipcbus_write_int(&w,passkey);ipcbus_write_map_end(&w);
	int r=call(t,"UserConfirmReply",&w);ipcbus_writer_fini(&w);return r;
}

static int load_key(struct security_test*t,unsigned type){
	ipcbus_writer w;uint8_t key[16];memset(key,0x55,sizeof(key));
	char address[18];ba2str(&t->addr,address);
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,address);
	ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,false);
	ipcbus_write_key(&w,"Key");ipcbus_write_blob(&w,key,sizeof(key));
	ipcbus_write_key(&w,"Size");ipcbus_write_int(&w,16);
	ipcbus_write_key(&w,"Type");ipcbus_write_int(&w,type);
	ipcbus_write_key(&w,"Authenticated");ipcbus_write_bool(&w,type==5||type==8);
	ipcbus_write_key(&w,"SC");ipcbus_write_bool(&w,type>=7);ipcbus_write_map_end(&w);
	int r=call(t,"LoadLinkKeys",&w);ipcbus_writer_fini(&w);return r;
}

static bool key_state(struct security_test*t,unsigned count,bool authenticated){
	uint64_t reply[128];size_t len=0;int status=0;
	int r=selftest_wait_call(t->bus,t->hdev->path,"GetKeys",NULL,0,reply,sizeof(reply),&len,&status,0);
	ipcbus_view keys=ipcbus_view_root(reply,len,NULL);bool auth=!authenticated;
	if(r||status||ipcbus_view_count(keys)!=count)return false;
	return !count||(ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(keys,0),"Authenticated"),&auth)&&auth==authenticated);
}

static void notify_key(struct security_test*t,unsigned type){
	uint8_t data[23];memcpy(data,&t->addr,6);memset(data+6,0x55,16);data[22]=type;
	hci_vhci_event(t->hdev,0x18,data,sizeof(data));
}

static void finish_security(struct security_test*t,unsigned handle){
	uint8_t auth[]={0,handle,handle>>8},encrypt[]={0,handle,handle>>8,1};
	hci_vhci_event(t->hdev,6,auth,sizeof(auth));hci_vhci_event(t->hdev,8,encrypt,sizeof(encrypt));drain(t);
}

static void test_classic(bool cached,unsigned type,bool mitm){
	struct security_test*t=create();struct hci_conn*c=NULL;unsigned before=failed;
	bool authenticated=type==5||type==8,reject=mitm&&!authenticated;
	if(!t||!t->bus)goto done;
	if(cached&&!check(!load_key(t,type),"load a classic bond with its actual authentication level"))goto done;
	if(!check(!hci_conn_complete(t->hdev,11,&t->addr,false),"create the classic pairing connection"))goto done;
	c=hci_conn_lookup_handle(t->hdev,11);t->expected=c->serial;
	check(!pair(t,c,mitm),"request the configured classic authentication level");
	check(pair(t,c,!mitm)==EBUSY&&c->require_mitm==mitm,"an in-flight pairing cannot change its authentication requirement");
	if(cached){
		hci_vhci_event(t->hdev,0x17,&t->addr,6);drain(t);
		check(t->key_reply==(reject?0U:1U)&&t->key_negative==(reject?1U:0U),"cached key replies respect the requested authentication level");
	}else{
		hci_vhci_event(t->hdev,0x31,&t->addr,6);drain(t);
		check(t->io_reply==1&&t->auth_type==(mitm?5:4),"IO capability replies advertise the configured authentication requirement");
		notify_key(t,type);drain(t);
	}
	finish_security(t,11);receive_events(t);
	if(reject){
		check(c->security_failed&&!c->encrypted&&!c->authenticated&&!c->pairing&&t->disconnect,
			"classic downgrade clears security and requests teardown before later controller success");
		check(!t->encrypt&&!t->paired&&!t->encrypted&&t->pair_errors&&!t->new_keys,
			"late auth and encryption events cannot publish successful pairing or an unauthenticated bond");
		check(bt_profile_connect(c)==EACCES&&!c->profile,"a rejected classic pairing cannot activate a profile");
		check(key_state(t,cached?1:0,false),"a rejected key is not added to the bond cache");
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		identity(&w,c);ipcbus_write_map_end(&w);
		check(!call(t,"Disconnect",&w),"failed security still permits an explicit teardown request");ipcbus_writer_fini(&w);
	}else{
		check(c->encrypted&&c->authenticated==authenticated&&t->encrypt==1&&t->paired==1&&t->encrypted==1,
			"permitted classic pairing completes with its achieved authentication level");
		check(t->new_keys==(cached?0U:1U)&&key_state(t,1,authenticated),"permitted bonds retain the actual authentication flag");
		check(!bt_profile_connect(c)&&c->profile,"permitted classic security allows profile activation");
	}
	check(!t->wrong_target,"classic pairing notifications carry the original connection identity");
done:
	if(failed!=before)log_error("classic case cached=%u type=%u mitm=%u",cached,type,mitm);
	hci_conn_put(c);destroy(t);
}

struct owner_hold{struct hci_conn*conn;completion entered,release;};
static int hold_owner(struct hci_conn*conn,void*data){
	struct owner_hold*h=data;(void)conn;complete(&h->entered);
	while(wait_for_completion(&h->release)==EINTR);
	return 0;
}
static int owner_task(void*data){struct owner_hold*h=data;return hci_conn_call(h->conn,hold_owner,h);}

static void receive_fixed(struct hci_conn*conn,uint16_t cid,struct sk_buff*skb){
	(void)conn;(void)cid;receiver->payloads++;kfree_skb(skb);
}

static void acl_packet(struct security_test*t,unsigned handle,uint16_t cid){
	uint8_t packet[9];bt_put_le16(packet,handle|0x2000);bt_put_le16(packet+2,5);
	bt_put_le16(packet+4,1);bt_put_le16(packet+6,cid);packet[8]=0x55;
	hci_vhci_recv(t->hdev,HCI_ACLDATA_PKT,packet,sizeof(packet));
}

static void connection_event(struct security_test*t,unsigned handle,bool le){
	if(le){
		uint8_t data[19]={HCI_EV_LE_CONN_COMPLETE,0,handle,handle>>8};memcpy(data+6,&t->addr,6);
		hci_vhci_event(t->hdev,HCI_EV_LE_META,data,sizeof(data));
	}else{
		uint8_t data[11]={0,handle,handle>>8};memcpy(data+3,&t->addr,6);data[9]=1;
		hci_vhci_event(t->hdev,HCI_EV_CONN_COMPLETE,data,sizeof(data));
	}
}

static void test_generation(bool le){
	struct security_test*t=create();struct hci_conn*a=NULL,*b=NULL;task*worker=NULL;
	struct owner_hold hold={0};
	completion_init(&hold.entered,"security-owner-entered");completion_init(&hold.release,"security-owner-release");
	if(!t||!t->bus)goto done;
	if(!check(!hci_conn_complete(t->hdev,11,&t->addr,le),"create the original connection generation"))goto done;
	a=hci_conn_lookup_handle(t->hdev,11);drain(t);hold.conn=a;
	worker=task_create_kernel_ex("security-owner-test",owner_task,&hold,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	if(!check(worker!=NULL,"hold the management owner while RX processes lifecycle events"))goto done;
	if(!check(!selftest_wait_completion(&hold.entered),"management owner reaches the deterministic receive barrier"))goto done;
	uint8_t encrypt[]={0,11,0,1},disconnect[]={0,11,0,0x13};
	hci_vhci_event(t->hdev,8,encrypt,sizeof(encrypt));
	if(le){acl_packet(t,11,L2CAP_CID_ATT);acl_packet(t,11,L2CAP_CID_SMP);}
	else{
		uint8_t confirm[10];memcpy(confirm,&t->addr,6);bt_put_le32(confirm+6,123456);
		hci_vhci_event(t->hdev,0x33,confirm,sizeof(confirm));
	}
	hci_vhci_event(t->hdev,HCI_EV_DISCONN_COMPLETE,disconnect,sizeof(disconnect));connection_event(t,11,le);
	flush_work(&t->hdev->rx_work);b=hci_conn_lookup_handle(t->hdev,11);
	if(!check(b&&b!=a&&b->serial!=a->serial&&a->closed,"RX replaces the handle before the held receive work resumes"))goto done;
	if(le){receiver=t;b->l2cap->fixed_recv=receive_fixed;}else b->pairing=true;
	complete_all(&hold.release);while(task_join(worker,NULL)==EINTR){}worker=NULL;drain(t);receive_events(t);
	check(!b->encrypted&&!b->authenticated&&!b->confirm_pending&&!b->smp&&!b->profile&&!t->payloads&&!t->encrypted&&!t->prompts,
		"old encryption, classic prompts and ACL payload cannot enter the replacement connection");
	check(kref_read(&a->ref)==1,"discarded receive work drops every reference to the old generation");
	if(le){
		acl_packet(t,11,L2CAP_CID_ATT);hci_vhci_event(t->hdev,8,encrypt,sizeof(encrypt));drain(t);
		check(t->payloads==1&&b->encrypted,"the replacement still accepts its own ACL and encryption event");
	}
done:
	complete_all(&hold.release);if(worker)while(task_join(worker,NULL)==EINTR);
	if(t&&t->hdev)drain(t);
	hci_conn_put(a);hci_conn_put(b);receiver=NULL;destroy(t);
}

static void test_dual(bool le_first){
	struct security_test*t=create();struct hci_conn*le=NULL,*classic=NULL;
	unsigned classic_handle=le_first?12:11,le_handle=le_first?11:12;
	if(!t||!t->bus)goto done;
	connection_event(t,le_handle,true);connection_event(t,classic_handle,false);drain(t);
	le=hci_conn_lookup_handle(t->hdev,le_handle);classic=hci_conn_lookup_handle(t->hdev,classic_handle);
	if(!check(le&&classic,"dual-mode peer has simultaneous links in either handle order"))goto done;
	t->expected=classic->serial;
	classic->encrypted=true;classic->require_mitm=true;
	check(bt_profile_connect(classic)==EACCES&&!classic->profile,"encryption alone cannot open a profile requiring authentication");
	bt_profile_close(classic);classic->encrypted=false;
	check(!pair(t,classic,true),"start authentication on the classic link only");
	hci_vhci_event(t->hdev,0x17,&t->addr,6);hci_vhci_event(t->hdev,0x31,&t->addr,6);
	uint8_t data[10];memcpy(data,&t->addr,6);bt_put_le32(data+6,123456);
	hci_vhci_event(t->hdev,0x33,data,sizeof(data));drain(t);receive_events(t);
	check(t->key_negative==1&&t->io_reply==1&&!t->io_negative&&classic->confirm_pending&&!le->confirm_pending&&t->prompts==1,
		"classic key, capability and confirmation events select the classic transport");
	check(!confirm(t,classic,true,0),"reply to the classic numeric confirmation");
	notify_key(t,5);finish_security(t,classic_handle);receive_events(t);
	check(classic->encrypted&&classic->authenticated&&t->paired==1&&!t->wrong_target,
		"classic completion and notifications retain the classic connection identity");
	check(!le->encrypted&&!le->authenticated&&!le->pairing&&!le->smp&&!le->profile,
		"same-address LE state remains untouched by classic security events");
done:
	hci_conn_put(le);hci_conn_put(classic);destroy(t);
}

struct command_wait{struct hci_conn*conn;completion entered;int result;};
static int command_task(void*data){
	struct command_wait*w=data;uint8_t param[]={w->conn->handle,w->conn->handle>>8};
	complete(&w->entered);
	w->result=hci_conn_cmd_sync(w->conn,0x1408,sizeof(param),param,1000,NULL);return 0;
}

static void test_command_generation(void){
	struct security_test*t=create();struct hci_conn*a=NULL,*b=NULL;task*worker=NULL;
	struct command_wait w={.result=EIO};mutex*gate=NULL;bool locked=false;
	completion_init(&w.entered,"security-command-entered");
	if(!t||!t->bus)goto done;
	if(!check(!hci_conn_complete(t->hdev,11,&t->addr,false),"create a connection for a delayed command"))goto done;
	a=hci_conn_lookup_handle(t->hdev,11);drain(t);w.conn=a;
	gate=&t->hdev->cmd_lock;mutex_lock_uninterruptible(gate);locked=true;
	worker=task_create_kernel_ex("security-command-test",command_task,&w,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	if(!check(worker&&!selftest_wait_completion(&w.entered),"delay an admitted connection command behind a transmit lock"))goto done;
	uint8_t disconnect[]={0,11,0,0x13};
	hci_vhci_event(t->hdev,HCI_EV_DISCONN_COMPLETE,disconnect,sizeof(disconnect));connection_event(t,11,false);
	flush_work(&t->hdev->rx_work);b=hci_conn_lookup_handle(t->hdev,11);
	check(b&&b!=a&&a->closed,"replace the command's connection while its handle is queued");
	mutex_unlock(gate);locked=false;while(task_join(worker,NULL)==EINTR){}worker=NULL;drain(t);
	check(w.result==ENOTCONN&&!t->size_reads&&!t->hdev->faulted,"stale commands neither reach the replacement nor fault its controller");
	if(b){
		uint8_t param[]={11,0};
		check(!hci_conn_cmd_sync(b,0x1408,sizeof(param),param,1000,NULL)&&t->size_reads==1,
			"cancelling the stale command preserves credits for the replacement");
		t->disconnect_first=true;uint8_t disconnect[]={11,0,0x13};
		check(!hci_conn_cmd_sync(b,HCI_OP_DISCONNECT,sizeof(disconnect),disconnect,1000,NULL)&&b->closed,
			"a successful Disconnect may delete its own connection before command completion");
	}
done:
	if(locked)mutex_unlock(gate);
	if(worker)while(task_join(worker,NULL)==EINTR);
	hci_conn_put(a);hci_conn_put(b);destroy(t);
}

static void prompt(struct security_test*t,bool passkey){
	uint8_t data[10];memcpy(data,&t->addr,6);bt_put_le32(data+6,123456);
	hci_vhci_event(t->hdev,passkey?0x34:0x33,data,passkey?6:sizeof(data));drain(t);
}

static void test_confirmation_identity(bool passkey,bool accept){
	struct security_test*t=create();struct hci_conn*a=NULL,*b=NULL;
	if(!t||!t->bus)goto done;
	if(!check(!hci_conn_complete(t->hdev,11,&t->addr,false),"create peer A for an unanswered confirmation"))goto done;
	a=hci_conn_lookup_handle(t->hdev,11);
	check(!pair(t,a,true),"start peer A's pairing");prompt(t,passkey);receive_events(t);
	uint8_t disconnected[]={0,11,0,0x13};hci_vhci_event(t->hdev,HCI_EV_DISCONN_COMPLETE,disconnected,sizeof(disconnected));
	t->addr.b[0]=8;connection_event(t,11,false);drain(t);b=hci_conn_lookup_handle(t->hdev,11);
	if(!check(b&&a->closed&&b->serial!=a->serial,"peer B reuses the handle with a different connection serial"))goto done;
	t->expected=b->serial;check(!pair(t,b,true),"start peer B's independent pairing");prompt(t,passkey);
	check(confirm(t,a,true,0)==ENOTCONN&&confirm(t,a,false,0)==ENOTCONN&&confirm(t,a,true,123456)==ENOTCONN,
		"stale accept, reject and passkey replies cannot target peer B");
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);identity(&w,a);
	ipcbus_write_key(&w,"MITM");ipcbus_write_bool(&w,true);ipcbus_write_map_end(&w);
	check(call(t,"Pair",&w)==ENOTCONN&&call(t,"Disconnect",&w)==ENOTCONN&&call(t,"ConnectProfile",&w)==ENOTCONN,
		"all connection methods reject peer A's recycled handle identity");ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Handle");ipcbus_write_int(&w,11);ipcbus_write_key(&w,"Accept");ipcbus_write_bool(&w,true);ipcbus_write_map_end(&w);
	check(call(t,"UserConfirmReply",&w)==EINVAL,"connection identity is mandatory rather than inferred from the handle");ipcbus_writer_fini(&w);
	receive_events(t);
	check((passkey?b->passkey_pending:b->confirm_pending)&&!b->closed&&!b->encrypted&&!t->new_keys&&!t->paired&&!b->profile&&
		!t->confirm_replies&&!t->reject_replies&&key_state(t,0,false),"stale replies leave B's prompt, keys and security unchanged");
	check(!confirm(t,b,accept,123456),"a reply with peer B's current identity reaches the controller");
	if(accept){notify_key(t,5);finish_security(t,11);}else drain(t);
	receive_events(t);
	check(accept?(b->encrypted&&t->paired==1&&t->new_keys==1&&t->confirm_replies==1):
		(!b->encrypted&&!t->paired&&!t->new_keys&&t->reject_replies==1),"current identity permits the intended accept or reject");
	check(!t->wrong_target,"pairing replies and notifications stay attached to peer B's serial");
done:
	hci_conn_put(a);hci_conn_put(b);destroy(t);
}

struct transmit_race{struct security_test*t;struct hci_conn*conn;completion started,done;bool acl;int result;};
static int transmit_task(void*data){
	struct transmit_race*r=data;uint8_t param[]={11,0};
	if(r->acl){r->result=l2cap_send(r->conn,0x40,param,1);flush_work(&r->t->hdev->acl_work);}
	else r->result=hci_conn_cmd_sync(r->conn,0x1408,sizeof(param),param,2000,NULL);
	return 0;
}
static int replace_task(void*data){
	struct transmit_race*r=data;uint8_t event[]={0,11,0,0x13};
	hci_vhci_event(r->t->hdev,HCI_EV_DISCONN_COMPLETE,event,sizeof(event));connection_event(r->t,11,false);
	complete(&r->started);flush_work(&r->t->hdev->rx_work);complete(&r->done);return 0;
}

static void test_transmit_admission(bool acl){
	struct security_test*t=create();struct hci_conn*a=NULL,*b=NULL;task*sender=NULL,*replacement=NULL;
	struct transmit_race r={.t=t,.acl=acl,.result=EIO};
	completion_init(&r.started,"security-replacement-started");completion_init(&r.done,"security-replacement-done");
	if(!t||!t->bus)goto done;
	if(!check(!hci_conn_complete(t->hdev,11,&t->addr,false),"create a connection for post-validation transmit"))goto done;
	a=hci_conn_lookup_handle(t->hdev,11);r.conn=a;t->expected=a->serial;drain(t);t->hold_send=true;
	sender=task_create_kernel_ex("security-send-test",transmit_task,&r,TASK_PRIORITY_DEFAULT,false);
	if(sender&&task_start(sender)){task_free(sender);sender=NULL;}
	if(!check(sender&&!selftest_wait_completion(&t->send_entered),"hold the transport after the core identity check"))goto done;
	replacement=task_create_kernel_ex("security-replace-test",replace_task,&r,TASK_PRIORITY_DEFAULT,false);
	if(replacement&&task_start(replacement)){task_free(replacement);replacement=NULL;}
	if(!check(replacement&&!selftest_wait_completion(&r.started),"deliver disconnect and reconnect while transport admission is held"))goto done;
	check(wait_for_completion_timeout(&r.done,50)==ETIMEDOUT&&!a->closed,"RX lifecycle waits for the admitted transport submission");
	complete_all(&t->send_release);
	while(task_join(sender,NULL)==EINTR){}
	sender=NULL;
	while(task_join(replacement,NULL)==EINTR){}
	replacement=NULL;drain(t);b=hci_conn_lookup_handle(t->hdev,11);
	check(b&&b!=a&&a->closed&&t->submitted==1&&!t->bad_submit&&!t->hdev->faulted,
		"command and ACL bytes reach A before the replacement is admitted");
	check(r.result==(acl?0:ENOTCONN),"completion after replacement never reports security for the old connection as current");
done:
	if(t)complete_all(&t->send_release);
	if(sender)while(task_join(sender,NULL)==EINTR);
	if(replacement)while(task_join(replacement,NULL)==EINTR);
	hci_conn_put(a);hci_conn_put(b);destroy(t);
}

static int security_selftest(void){
	passed=failed=0;test_generation(true);test_generation(false);
	test_command_generation();test_transmit_admission(false);test_transmit_admission(true);
	for(unsigned p=0;p<2;p++)for(unsigned a=0;a<2;a++)test_confirmation_identity(p,a);
	for(unsigned type=4;type<=8;type++)if(type!=6)for(unsigned cached=0;cached<2;cached++){
		test_classic(cached,type,true);if(type==4||type==7)test_classic(cached,type,false);
	}
	test_dual(true);test_dual(false);
	log_info("Bluetooth security self test done: %u passed, %u failed",passed,failed);return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(bluetooth_security,"bluetooth-security","Bluetooth connection generations and authentication",security_selftest,SELFTEST_DEFAULT);
