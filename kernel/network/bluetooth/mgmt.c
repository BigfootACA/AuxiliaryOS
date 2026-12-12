/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/ns/capable.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/ns/capable.h>
#include<kernel/bluetooth/profile.h>
#include<kernel/bluetooth/profile_transport.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/time/timer.h>
#include<kernel/task/task-api.h>

#define BT_KEYS_MAX 32U
#define BT_JOBS_MAX 64U

enum job_type{JOB_CONNECT,JOB_DISCONNECT,JOB_PAIR,JOB_CONFIRM,JOB_LOAD,JOB_PROFILE,JOB_SNAPSHOT,JOB_KEYS,JOB_RESOLVE,JOB_EVENT,JOB_FIXED,JOB_LINK,JOB_ACL,JOB_CALL};
struct mgmt_job{
	struct mgmt_job*next;
	enum job_type type;
	struct hci_conn*conn;
	struct sk_buff*skb;
	ipcbus_kcall*call;
	completion done;
	int result;
	bdaddr_t addr;
	struct bt_key key;
	uint16_t handle,cid;
	uint8_t event,addr_type;
	unsigned value;
	bool wait,le,accept,mitm,connected;
	int(*fn)(struct hci_conn*,void*);
	void*data;
};

struct hci_mgmt{
	struct hci_dev*hdev;
	workqueue*wq;
	work_struct work;
	delayed_work timeout;
	spinlock lock;
	struct mgmt_job*head,**tail;
	unsigned count,nkeys;
	struct bt_key keys[BT_KEYS_MAX];
	ipcbus_kchannel*events,*new_key;
	ipcbus_kmethod*methods[11];
	bool disabled;
	uint64_t seq;
};

static struct bt_key*find_key(struct hci_mgmt*m,const bdaddr_t*addr,bool le,unsigned type){
	for(unsigned i=0;i<m->nkeys;i++){
		struct bt_key*k=&m->keys[i];
		if(k->le==le&&(!le||k->addr_type==type)&&!memcmp(&k->addr,addr,6))return k;
	}
	if(le&&type==1&&(addr->b[5]&0xc0)==0x40)for(unsigned i=0;i<m->nkeys;i++){
		struct bt_key*k=&m->keys[i];uint8_t hash[16]={0};
		if(!k->le||!k->has_irk)continue;
		memcpy(hash,addr->b+3,3);
		if(!smp_e(k->irk,hash)&&bt_crypto_equal(hash,addr->b,3))return k;
	}
	return NULL;
}

static int save_key(struct hci_mgmt*m,const struct bt_key*key){
	struct bt_key*k=find_key(m,&key->addr,key->le,key->addr_type);
	if(!k){if(m->nkeys==BT_KEYS_MAX)return ENOSPC;k=&m->keys[m->nkeys++];}
	*k=*key;
	return 0;
}

void hci_mgmt_notify(struct hci_conn*conn,const char*event,int error,unsigned value){
	struct hci_mgmt*m=conn->hdev->mgmt;
	if(!m)return;
	ipcbus_writer w;
	const void*data;
	size_t len;
	char addr[18];ba2str(&conn->dst,addr);
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Event");ipcbus_write_string(&w,event);
	ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,addr);
	ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,conn->dst_type);
	ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,conn->le);
	ipcbus_write_key(&w,"Handle");ipcbus_write_int(&w,conn->handle);
	ipcbus_write_key(&w,"Connection");ipcbus_write_int(&w,conn->serial);
	ipcbus_write_key(&w,"Status");ipcbus_write_int(&w,error);
	ipcbus_write_key(&w,"Value");ipcbus_write_int(&w,value);
	ipcbus_write_key(&w,"Sequence");ipcbus_write_int(&w,++m->seq);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kchannel_send(m->events,data,len);
	ipcbus_writer_fini(&w);
}

static int write_key(ipcbus_writer*out,struct hci_dev*hdev,const struct bt_key*key){
	ipcbus_writer w;
	const void*data;
	size_t len;
	char addr[18],local[18];ba2str(&key->addr,addr);ba2str(&hdev->bdaddr,local);
	ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,addr);
	ipcbus_write_key(&w,"AdapterAddress");ipcbus_write_string(&w,local);
	ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,key->addr_type);
	ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,key->le);
	ipcbus_write_key(&w,"Key");ipcbus_write_blob(&w,key->key,16);
	ipcbus_write_key(&w,"Size");ipcbus_write_int(&w,key->size);
	ipcbus_write_key(&w,"Type");ipcbus_write_int(&w,key->type);
	ipcbus_write_key(&w,"Authenticated");ipcbus_write_bool(&w,key->authenticated);
	ipcbus_write_key(&w,"SC");ipcbus_write_bool(&w,key->sc);
	ipcbus_write_key(&w,"EDIV");ipcbus_write_int(&w,key->ediv);
	ipcbus_write_key(&w,"Rand");ipcbus_write_blob(&w,key->rand,8);
	ipcbus_write_key(&w,"IRK");ipcbus_write_blob(&w,key->irk,key->has_irk?16:0);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_write_view(out,ipcbus_view_root(data,len,NULL));
	ipcbus_writer_fini(&w);
	return r;
}

void hci_mgmt_new_key(struct hci_conn*conn,const struct bt_key*key){
	struct hci_mgmt*m=conn->hdev->mgmt;
	if(!m||save_key(m,key))return;
	ipcbus_writer w;const void*data;size_t len;
	ipcbus_writer_init(&w,NULL,0);
	if(!write_key(&w,conn->hdev,key)&&!ipcbus_writer_finish(&w,&data,&len))ipcbus_kchannel_send(m->new_key,data,len);
	ipcbus_writer_fini(&w);
}

int hci_le_start_encrypt(struct hci_conn*conn,const struct bt_key*key){
	uint8_t param[28];
	bt_put_le16(param,conn->handle);memcpy(param+2,key->rand,8);bt_put_le16(param+10,key->ediv);memcpy(param+12,key->key,16);
	return hci_conn_cmd_sync(conn,0x2019,sizeof(param),param,HCI_INIT_TIMEOUT,NULL);
}

static int queue_job(struct hci_mgmt*m,struct mgmt_job*job){
	completion_init(&job->done,"bluetooth-management");
	uintn_t flags=spinlock_lock_irqsave(&m->lock);
	bool internal=job->type==JOB_CALL||(job->type==JOB_LINK&&!job->connected);
	int r=m->disabled?ENODEV:m->count>=BT_JOBS_MAX&&!internal?ENOBUFS:0;
	if(!r){*m->tail=job;m->tail=&job->next;m->count++;queue_work(m->wq,&m->work);}
	spinlock_unlock_irqrestore(&m->lock,flags);
	return r;
}

static void release_job(struct mgmt_job*j){
	hci_conn_put(j->conn);kfree_skb(j->skb);bt_crypto_zero(j,sizeof(*j));free(j);
}

int hci_mgmt_conn_init(struct hci_conn*c){
	c->close_job=zalloc(sizeof(*c->close_job));
	return c->close_job?0:ENOMEM;
}

void hci_mgmt_conn_free(struct hci_conn*c){free(c->close_job);c->close_job=NULL;}

int hci_conn_call(struct hci_conn*c,int(*fn)(struct hci_conn*,void*),void*data){
	struct hci_dev*hdev=c->hdev;
	if(__atomic_load_n(&hdev->mgmt_owner,__ATOMIC_ACQUIRE)==task_current())return fn(c,data);
	struct mgmt_job job={.type=JOB_CALL,.conn=c,.fn=fn,.data=data,.wait=true};
	int r=mutex_lock(&hdev->conn_lock);
	if(r)return r;
	struct hci_mgmt*m=hdev->mgmt;
	kref_get(&c->ref);
	r=m?queue_job(m,&job):ENODEV;
	mutex_unlock(&hdev->conn_lock);
	if(!r){while(wait_for_completion(&job.done)==EINTR){}r=job.result;}
	hci_conn_put(c);return r;
}

static void queue_async(struct hci_dev*hdev,struct mgmt_job*j){
	if(!j)return;
	if(!hdev->mgmt||queue_job(hdev->mgmt,j))release_job(j);
}

static struct hci_conn*find_classic(struct hci_dev*hdev,const uint8_t*addr){
	int id=0;struct hci_conn*c;
	mutex_lock_uninterruptible(&hdev->conn_lock);
	while((c=idr_get_next(&hdev->conn_hash,&id))){
		if(!c->le&&!c->closed&&!memcmp(&c->dst,addr,6)){kref_get(&c->ref);break;}
		id++;
	}
	mutex_unlock(&hdev->conn_lock);return c;
}

void hci_mgmt_event(struct hci_dev*hdev,uint8_t event,const uint8_t*data,unsigned len){
	struct mgmt_job*j=zalloc(sizeof(*j));
	if(!j)return;
	j->type=JOB_EVENT;j->event=event;j->skb=bt_skb_alloc(len,GFP_KERNEL);
	if(!j->skb){free(j);return;}
	if(event==6||event==8||event==0x30){
		if(len!=(event==8?4U:3U))goto malformed;
		j->conn=hci_conn_lookup_handle(hdev,bt_get_le16(data+1));
		if(j->conn&&event==6&&j->conn->le)goto malformed;
	}else if(event==HCI_EV_LE_META){
		if(len!=12)goto malformed;
		j->conn=hci_conn_lookup_handle(hdev,bt_get_le16(data));
		if(j->conn&&!j->conn->le)goto malformed;
	}else if(event!=4){
		unsigned size=event==0x18?23:event==0x33||event==0x3b?10:event==0x36?7:6;
		if(len!=size)goto malformed;
		j->conn=find_classic(hdev,data+(event==0x36?1:0));
	}
	if(event!=4&&!j->conn){release_job(j);return;}
	skb_put_data(j->skb,data,len);queue_async(hdev,j);
	return;
malformed:
	__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);release_job(j);
}

void hci_mgmt_fixed(struct hci_conn*conn,uint16_t cid,struct sk_buff*skb){
	struct mgmt_job*j=zalloc(sizeof(*j));
	if(!j){kfree_skb(skb);return;}
	j->type=JOB_FIXED;j->conn=conn;kref_get(&conn->ref);j->cid=cid;j->skb=skb;
	queue_async(conn->hdev,j);
}

void hci_mgmt_acl(struct hci_dev*hdev,struct sk_buff*skb){
	struct mgmt_job*j=zalloc(sizeof(*j));
	if(!j){kfree_skb(skb);return;}
	j->type=JOB_ACL;j->skb=skb;
	if(skb->len<4){__atomic_add_fetch(&hdev->malformed,1,__ATOMIC_RELAXED);release_job(j);return;}
	j->conn=hci_conn_lookup_handle(hdev,bt_get_le16(skb->data)&0x0fff);
	if(!j->conn){release_job(j);return;}
	queue_async(hdev,j);
}

void hci_mgmt_link(struct hci_conn*conn,bool connected){
	struct mgmt_job*j=connected?zalloc(sizeof(*j)):conn->close_job;
	if(!j)return;
	if(!connected)conn->close_job=NULL;
	j->type=JOB_LINK;j->conn=conn;kref_get(&conn->ref);j->connected=connected;
	if(connected)queue_async(conn->hdev,j);
	else{int r=queue_job(conn->hdev->mgmt,j);assert(!r);if(r)release_job(j);}
}

static int reject_security(struct hci_conn*c,int error){
	if(c->closed)return ENOTCONN;
	if(c->security_failed)return error;
	c->pairing=false;
	c->confirm_pending=c->passkey_pending=false;
	bt_profile_close(c);bt_profile_channel_security_lost(c,error);if(c->closed)return ENOTCONN;
	hci_mgmt_notify(c,"PairComplete",error,0);
	uint8_t param[]={c->handle,c->handle>>8,5};
	(void)hci_conn_cmd_sync(c,HCI_OP_DISCONNECT,sizeof(param),param,HCI_INIT_TIMEOUT,NULL);
	return error;
}

static int security_event(struct hci_mgmt*m,struct mgmt_job*j){
	struct hci_dev*hdev=m->hdev;
	const uint8_t*p=j->skb->data;
	unsigned len=j->skb->len;
	struct hci_conn*c=j->conn;
	uint8_t param[28];
	int r=0;
	if(j->event==4){
		if(len!=10)return EPROTO;
		memcpy(param,p,6);
		bool accept=hdev->connectable&&p[9]==1;
		param[6]=accept?1:0x0f;
		return hci_cmd_sync(hdev,accept?0x0409:0x040a,7,param,HCI_INIT_TIMEOUT,NULL);
	}
	if(!c||c->closed)return ENOTCONN;
	if(c->security_failed)return EACCES;
	if(j->event==HCI_EV_LE_META){
		if(len!=12)return EPROTO;
		uint16_t handle=c->handle;
		struct bt_key*k=c?find_key(m,&c->dst,true,c->dst_type):NULL;
		if(c&&c->smp&&c->smp->phase==SMP_WAIT_ENCRYPT)k=&c->smp->key;
		bool valid=k&&bt_crypto_equal(k->rand,p+2,8)&&k->ediv==bt_get_le16(p+10)&&
			(!c->require_mitm||k->authenticated);
		bt_put_le16(param,handle);
		if(valid){memcpy(param+2,k->key,16);c->authenticated=k->authenticated;}
		r=hci_conn_cmd_sync(c,valid?0x201a:0x201b,valid?18:2,param,HCI_INIT_TIMEOUT,NULL);
		bt_crypto_zero(param,sizeof(param));return r;
	}
	if(j->event==6||j->event==8||j->event==0x30){
		if(len!=(j->event==8?4U:3U))return EPROTO;
		if(c){
			if(j->event==6){
				if(p[0]||(c->require_mitm&&!c->authenticated))return reject_security(c,hci_status_errno(p[0])?:EACCES);
				bt_put_le16(param,c->handle);param[2]=1;
				r=hci_conn_cmd_sync(c,0x0413,3,param,HCI_INIT_TIMEOUT,NULL);
				goto done;
			}
				mutex_lock_uninterruptible(&c->profile_lock);
				c->encrypted=!p[0]&&(j->event==0x30||p[3]);
				mutex_unlock(&c->profile_lock);
			if(c->encrypted&&c->require_mitm&&!c->authenticated&&!c->le)return reject_security(c,EACCES);
			if(c->encrypted&&!c->le){
				struct sk_buff*size=NULL;bt_put_le16(param,c->handle);
				r=hci_conn_cmd_sync(c,0x1408,2,param,HCI_INIT_TIMEOUT,&size);
				if(!r&&(!size||size->len!=4||bt_get_le16(size->data+1)!=c->handle||size->data[3]!=16))r=EACCES;
				kfree_skb(size);
				if(c->closed)return ENOTCONN;
				if(r){
					mutex_lock_uninterruptible(&c->profile_lock);
					c->encrypted=false;
					mutex_unlock(&c->profile_lock);
				}
			}
			smp_encrypt_change(c,c->encrypted,hci_status_errno(p[0]));
			hci_mgmt_notify(c,"Encrypted",r?:hci_status_errno(p[0]),c->encrypted);
			if(!c->encrypted){
				bt_profile_close(c);bt_profile_channel_security_lost(c,EACCES);bt_put_le16(param,c->handle);param[2]=5;
				hci_conn_cmd_sync(c,HCI_OP_DISCONNECT,3,param,HCI_INIT_TIMEOUT,NULL);
			}
			if(c->pairing&&c->le&&(!c->smp||c->smp->phase==SMP_DONE||c->smp->phase==SMP_FAILED)){
				c->pairing=false;hci_mgmt_notify(c,"PairComplete",c->encrypted?0:EACCES,0);
			}
			if(c->pairing&&!c->le){
				c->pairing=false;
				hci_mgmt_notify(c,"PairComplete",c->encrypted?0:EACCES,0);
			}
		}
	}else{
		if(len<6)return EPROTO;
		memcpy(param,p,6);
			switch(j->event){
			case 0x16:r=hci_conn_cmd_sync(c,0x040e,6,param,HCI_INIT_TIMEOUT,NULL);break;
			case 0x17:
				{
					struct bt_key*k=find_key(m,&c->dst,false,0);
					if(k&&(!c->require_mitm||k->authenticated)){c->authenticated=k->authenticated;memcpy(param+6,k->key,16);r=hci_conn_cmd_sync(c,0x040b,22,param,HCI_INIT_TIMEOUT,NULL);}
					else{c->authenticated=false;r=hci_conn_cmd_sync(c,0x040c,6,param,HCI_INIT_TIMEOUT,NULL);}
					break;
				}
			case 0x18:
				if(len!=23){r=EPROTO;break;}
				if(!c->pairing){r=EACCES;break;}
				{
					struct bt_key key={.addr=c->dst,.size=16,.type=p[22],.authenticated=p[22]==5||p[22]==8,.sc=p[22]>=7};
					if(key.type==6){
						struct bt_key*old=find_key(m,&c->dst,false,0);
						if(old){key.type=old->type;key.authenticated=old->authenticated;key.sc=old->sc;}
					}
					if(key.type!=4&&key.type!=5&&key.type!=7&&key.type!=8){
						r=reject_security(c,EACCES);break;
					}
					memcpy(key.key,p+6,16);c->authenticated=key.authenticated;
					if(c->require_mitm&&!key.authenticated){
						r=reject_security(c,EACCES);
					}else hci_mgmt_new_key(c,&key);
					bt_crypto_zero(&key,sizeof(key));
					break;
				}
			case 0x31:
				if(!c->pairing){param[6]=0x18;r=hci_conn_cmd_sync(c,0x0434,7,param,HCI_INIT_TIMEOUT,NULL);break;}
				param[6]=1;param[7]=0;param[8]=c->require_mitm?5:4;
				r=hci_conn_cmd_sync(c,0x042b,9,param,HCI_INIT_TIMEOUT,NULL);break;
			case 0x33:
				if(len!=10){r=EPROTO;break;}
				if(!c->pairing){r=EACCES;break;}
				c->confirm_pending=true;
				hci_mgmt_notify(c,"UserConfirmRequest",0,bt_get_le32(p+6));break;
			case 0x34:
				if(!c->pairing){r=EACCES;break;}
				c->passkey_pending=true;
				hci_mgmt_notify(c,"UserPasskeyRequest",0,0);break;
			case 0x3b:
				if(len==10)hci_mgmt_notify(c,"PasskeyNotify",0,bt_get_le32(p+6));
				else r=EPROTO;
				break;
			case 0x36:
				if(len!=7){r=EPROTO;break;}
				if(p[0]){c->pairing=false;hci_mgmt_notify(c,"PairComplete",hci_status_errno(p[0]),0);}break;
			default:break;
		}
	}
done:
	return r;
}

static int run_job(struct hci_mgmt*m,struct mgmt_job*j){
	struct hci_dev*hdev=m->hdev;
	struct hci_conn*c=j->conn;
	uint8_t param[28]={0};
	if(j->type==JOB_CALL)return j->fn(c,j->data);
	if(j->type==JOB_LOAD)return save_key(m,&j->key);
	if(j->type==JOB_RESOLVE){
		struct bt_key*key=find_key(m,&j->addr,j->le,j->addr_type);
		char addr[18];ba2str(key?&key->addr:&j->addr,addr);
		ipcbus_writer w;const void*data;size_t len;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,addr);
		ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,key?key->addr_type:j->addr_type);
		ipcbus_write_key(&w,"Bonded");ipcbus_write_bool(&w,key!=NULL);ipcbus_write_map_end(&w);
		int r=ipcbus_writer_finish(&w,&data,&len);if(!r)r=ipcbus_kcall_reply(j->call,data,len);
		ipcbus_writer_fini(&w);return r;
	}
	if(j->type==JOB_KEYS){
		ipcbus_writer w;const void*data;size_t len;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_array_begin(&w);
		int r=0;
		for(unsigned i=0;i<m->nkeys;i++)if((r=write_key(&w,hdev,&m->keys[i])))break;
		ipcbus_write_array_end(&w);
		if(!r)r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kcall_reply(j->call,data,len);
		ipcbus_writer_fini(&w);return r;
	}
	if(j->type==JOB_SNAPSHOT){
		ipcbus_writer w;const void*data;size_t len;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_array_begin(&w);
		mutex_lock_uninterruptible(&hdev->conn_lock);
		int id=0;struct hci_conn*link;
		while((link=idr_get_next(&hdev->conn_hash,&id))){
			id++;char addr[18];ba2str(&link->dst,addr);
			ipcbus_write_map_begin(&w);ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,addr);
			ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,link->le);
			ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,link->dst_type);
			ipcbus_write_key(&w,"Handle");ipcbus_write_int(&w,link->handle);
			ipcbus_write_key(&w,"Connection");ipcbus_write_int(&w,link->serial);
			ipcbus_write_key(&w,"Encrypted");ipcbus_write_bool(&w,link->encrypted);
			ipcbus_write_key(&w,"Authenticated");ipcbus_write_bool(&w,link->authenticated);
			ipcbus_write_key(&w,"Ready");ipcbus_write_bool(&w,bt_profile_ready(link));ipcbus_write_map_end(&w);
		}
		mutex_unlock(&hdev->conn_lock);ipcbus_write_array_end(&w);
		int r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kcall_reply(j->call,data,len);
		ipcbus_writer_fini(&w);return r;
	}
	if(j->type==JOB_LINK){
		if(!j->connected){bt_profile_channel_close(c,ENOTCONN);l2cap_conn_del(c);smp_cancel(c,ENOTCONN);bt_profile_close(c);}
		hci_mgmt_notify(c,j->connected?"Connected":"Disconnected",0,0);
		return 0;
	}
	if(hdev->closing||!hdev->powered)return ENETDOWN;
	if(c&&(c->closed||(c->security_failed&&j->type!=JOB_DISCONNECT)))return ENOTCONN;
	if(j->type==JOB_ACL){struct sk_buff*skb=j->skb;j->skb=NULL;l2cap_recv_acldata(c,skb);return 0;}
	if(j->type==JOB_FIXED){
		if(c->closed)return ENOTCONN;
		if(j->cid==L2CAP_CID_SMP&&!c->role&&j->skb->len==2&&j->skb->data[0]==11){
			if(j->skb->data[1]&~0x3d)return EPROTO;
			if(c->smp&&c->smp->phase!=SMP_DONE&&c->smp->phase!=SMP_FAILED)return EBUSY;
			j->type=JOB_PAIR;j->mitm=c->require_mitm||(j->skb->data[1]&4);
			return run_job(m,j);
		}
		if(j->cid==L2CAP_CID_SMP){struct sk_buff*skb=j->skb;j->skb=NULL;smp_recv(c,skb);}
		else if(j->cid==L2CAP_CID_ATT){struct sk_buff*skb=j->skb;j->skb=NULL;bt_profile_recv(c,skb);}
		return 0;
	}
	if(j->type==JOB_EVENT)return security_event(m,j);
	if(j->type==JOB_CONNECT){
		int r;
		if(hdev->le_scanning){uint8_t stop[]={0,0};if((r=hci_cmd_sync(hdev,HCI_OP_LE_SET_SCAN_ENABLE,2,stop,HCI_INIT_TIMEOUT,NULL)))return r;}
		if(hdev->inquiry&&(r=hci_cmd_sync(hdev,HCI_OP_INQUIRY_CANCEL,0,NULL,HCI_INIT_TIMEOUT,NULL)))return r;
		memcpy(param,&j->addr,6);
		if(j->le){
			uint8_t le[]={0x60,0,0x30,0,0,j->addr_type,0,0,0,0,0,0,0,0x18,0,0x28,0,0,0,0xf4,1,0,0,0,0};
			memcpy(le+6,&j->addr,6);
			return hci_cmd_sync(hdev,0x200d,sizeof(le),le,HCI_INIT_TIMEOUT,NULL);
		}
		bt_put_le16(param+6,0xcc18);param[8]=1;param[12]=1;
		return hci_cmd_sync(hdev,0x0405,13,param,HCI_INIT_TIMEOUT,NULL);
	}
	if(!c||c->closed)return ENOTCONN;
	switch(j->type){
		case JOB_DISCONNECT:
			bt_put_le16(param,c->handle);param[2]=0x13;
			return hci_conn_cmd_sync(c,HCI_OP_DISCONNECT,3,param,HCI_INIT_TIMEOUT,NULL);
		case JOB_PAIR:
			if(c->pairing)return EBUSY;
			c->pairing=true;c->pair_deadline=timer_read_milliseconds()+30000;
			c->require_mitm=j->mitm;
			if(c->le){
				struct bt_key*k=find_key(m,&c->dst,true,c->dst_type);
				if(k&&!c->role&&(!j->mitm||k->authenticated)){c->authenticated=k->authenticated;return hci_le_start_encrypt(c,k);}
				int r=smp_pair(c,j->mitm);if(r&&r!=EBUSY)c->pairing=false;return r;
			}
			c->authenticated=false;
			bt_put_le16(param,c->handle);
			return hci_conn_cmd_sync(c,0x0411,2,param,HCI_INIT_TIMEOUT,NULL);
		case JOB_CONFIRM:
			if(c->le)return smp_user_reply(c,j->accept,j->value);
			memcpy(param,&c->dst,6);
			if(c->passkey_pending){
				c->passkey_pending=false;bt_put_le32(param+6,j->value);
				return hci_conn_cmd_sync(c,j->accept?0x042e:0x042f,j->accept?10:6,param,HCI_INIT_TIMEOUT,NULL);
			}
			if(!c->confirm_pending)return EINVAL;
			c->confirm_pending=false;
			return hci_conn_cmd_sync(c,j->accept?0x042c:0x042d,6,param,HCI_INIT_TIMEOUT,NULL);
		case JOB_PROFILE:return bt_profile_connect(c);
		default:return EINVAL;
	}
}

static void mgmt_work(work_struct*work){
	struct hci_mgmt*m=container_of(work,struct hci_mgmt,work);
	__atomic_store_n(&m->hdev->mgmt_owner,task_current(),__ATOMIC_RELEASE);
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&m->lock);
		struct mgmt_job*j=m->head;
		if(j){m->head=j->next;if(!m->head)m->tail=&m->head;m->count--;}
		spinlock_unlock_irqrestore(&m->lock,flags);
		if(!j)break;
		j->result=run_job(m,j);
		if(j->wait)complete(&j->done);
		else release_job(j);
	}
	__atomic_store_n(&m->hdev->mgmt_owner,NULL,__ATOMIC_RELEASE);
}

static void timeout_work(work_struct*work){
	struct hci_mgmt*m=container_of(to_delayed_work(work),struct hci_mgmt,timeout);
	__atomic_store_n(&m->hdev->mgmt_owner,task_current(),__ATOMIC_RELEASE);
	int id=0;
	struct hci_conn*c;
	for(;;){
		mutex_lock_uninterruptible(&m->hdev->conn_lock);
		c=idr_get_next(&m->hdev->conn_hash,&id);
		if(c){kref_get(&c->ref);id++;}
		mutex_unlock(&m->hdev->conn_lock);
		if(!c)break;
		if(c->smp&&timer_read_milliseconds()>c->smp->deadline)smp_cancel(c,ETIMEDOUT);
		bt_profile_timeout(c,timer_read_milliseconds());
		if(c->pairing&&(!c->le||!c->smp||c->smp->phase==SMP_DONE||c->smp->phase==SMP_FAILED)&&
			timer_read_milliseconds()>c->pair_deadline){
			c->pairing=false;c->confirm_pending=c->passkey_pending=false;
			hci_mgmt_notify(c,"PairComplete",ETIMEDOUT,0);
		}
		hci_conn_put(c);
	}
	if(!m->disabled)queue_delayed_work(m->wq,&m->timeout,1000);
	__atomic_store_n(&m->hdev->mgmt_owner,NULL,__ATOMIC_RELEASE);
}

static bool parse_addr(ipcbus_view v,bdaddr_t*addr){
	size_t len;
	const char*p=ipcbus_view_string(v,&len);
	if(!p||len!=17)return false;
	for(unsigned i=0;i<6;i++){
		unsigned byte=0;
		for(unsigned k=0;k<2;k++){
			char c=p[i*3+k];unsigned n=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:16;
			if(n==16)return false;
			byte=(byte<<4)|n;
		}
		addr->b[5-i]=byte;
		if(i<5&&p[i*3+2]!=':')return false;
	}
	return true;
}

static bool integer(ipcbus_view v,const char*name,unsigned max,unsigned*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(v,name),&value)||value<0||(uint64_t)value>max)return false;
	*out=value;return true;
}

static int submit_call(ipcbus_kcall*call,struct hci_mgmt*m,enum job_type type){
	struct mgmt_job *j;

	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	j = zalloc(sizeof(*j));
	if(!j)return -ENOMEM;
	ipcbus_view v=ipcbus_kcall_request(call);
	unsigned number=0;
	int r=EINVAL;
	j->type=type;j->wait=true;
	if(type==JOB_SNAPSHOT||type==JOB_KEYS)j->call=call;
	else if(type==JOB_CONNECT||type==JOB_LOAD||type==JOB_RESOLVE){
		if(!parse_addr(ipcbus_view_get(v,"Address"),&j->addr)||!ipcbus_view_bool(ipcbus_view_get(v,"LE"),&j->le))goto done;
		if(j->le&&!integer(v,"AddressType",1,&number))goto done;
		j->addr_type=number;
		if(type==JOB_RESOLVE)j->call=call;
	}else{
		if(!integer(v,"Handle",0x0eff,&number))goto done;
		int64_t serial;
		if(!ipcbus_view_int(ipcbus_view_get(v,"Connection"),&serial)||serial<=0)goto done;
		j->conn=hci_conn_lookup_handle(m->hdev,number);
		if(!j->conn||j->conn->closed||j->conn->serial!=(uint64_t)serial){r=ENOTCONN;goto done;}
	}
	if(type==JOB_PAIR){if(!ipcbus_view_bool(ipcbus_view_get(v,"MITM"),&j->mitm))goto done;}
	if(type==JOB_CONFIRM){
		if(!ipcbus_view_bool(ipcbus_view_get(v,"Accept"),&j->accept))goto done;
		if(ipcbus_view_get(v,"Passkey").at&&!integer(v,"Passkey",999999,&j->value))goto done;
	}
	if(type==JOB_LOAD){
		struct bt_key*k=&j->key;
		*k=(struct bt_key){.addr=j->addr,.addr_type=j->addr_type,.le=j->le};
		size_t len;const uint8_t*key=ipcbus_view_blob(ipcbus_view_get(v,"Key"),&len);
		if(!key||len!=16)goto done;
		memcpy(k->key,key,16);
		if(!integer(v,"Size",16,&number)||number!=16)goto done;
		k->size=number;
		if(!ipcbus_view_bool(ipcbus_view_get(v,"Authenticated"),&k->authenticated)||
			!ipcbus_view_bool(ipcbus_view_get(v,"SC"),&k->sc))goto done;
		if(!k->le){
			if(!integer(v,"Type",8,&number)||(number!=4&&number!=5&&number!=7&&number!=8))goto done;
			k->type=number;
			if(k->authenticated!=(number==5||number==8)||k->sc!=(number>=7))goto done;
		}
		else{
			if(!integer(v,"EDIV",65535,&number))goto done;
			k->ediv=number;
			key=ipcbus_view_blob(ipcbus_view_get(v,"Rand"),&len);if(!key||len!=8)goto done;
			memcpy(k->rand,key,8);
			if(ipcbus_view_get(v,"IRK").at){
				key=ipcbus_view_blob(ipcbus_view_get(v,"IRK"),&len);if(!key||(len&&len!=16))goto done;
				if(len){memcpy(k->irk,key,16);k->has_irk=true;}
			}
		}
	}
	r=queue_job(m,j);
	if(!r){while(wait_for_completion(&j->done)==EINTR){}r=j->result;}
done:
	release_job(j);return -r;
}

static int connect_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_CONNECT);}
static int disconnect_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_DISCONNECT);}
static int pair_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_PAIR);}
static int confirm_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_CONFIRM);}
static int load_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_LOAD);}
static int profile_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_PROFILE);}

static bool profile_request(ipcbus_view v,enum bt_profile_channel_kind*kind,
	uint16_t*handle,uint64_t*serial){
	if(!v.at||ipcbus_view_type(v)!=IPCBUS_TYPE_MAP||ipcbus_view_count(v)!=3)return false;
	bool got_handle=false,got_serial=false,got_kind=false;
	for(size_t i=0;i<ipcbus_view_count(v);i++){
		const char*key=ipcbus_view_key_at(v,i,NULL);
		if(!key)return false;
		for(size_t j=0;j<i;j++)if(!strcmp(key,ipcbus_view_key_at(v,j,NULL)))return false;
		if(!strcmp(key,"Handle")){
			unsigned value;
			if(got_handle||!integer(v,key,0x0eff,&value)||!value)return false;
			*handle=value;got_handle=true;
		}else if(!strcmp(key,"Connection")){
			int64_t value;
			if(got_serial||!ipcbus_view_int(ipcbus_view_get(v,key),&value)||value<=0)return false;
			*serial=value;got_serial=true;
		}else if(!strcmp(key,"Kind")){
			const char*value=ipcbus_view_string(ipcbus_view_get(v,key),NULL);
			if(got_kind||!value)return false;
			if(!strcmp(value,"sdp"))*kind=BT_PROFILE_CHANNEL_SDP;
			else if(!strcmp(value,"signal"))*kind=BT_PROFILE_CHANNEL_SIGNAL;
			else if(!strcmp(value,"media"))*kind=BT_PROFILE_CHANNEL_MEDIA;
			else return false;
			got_kind=true;
		}else return false;
	}
	return got_handle&&got_serial&&got_kind;
}

static int profile_channel_call(ipcbus_kcall*call,void*data){
	struct hci_mgmt*m=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	enum bt_profile_channel_kind kind;
	uint16_t handle;
	uint64_t serial;
	uid_t uid;
	struct hci_conn*conn=NULL;
	struct file*fo=NULL;
	uint16_t imtu=0,omtu=0;
	ipcbus_writer writer;
	const void*answer;
	size_t length;
	int r;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid||(ipcbus_kcall_role(call)!=AUX_ROLE_SERVICE&&
		!ipcbus_kcall_full_admin(call,NS_CAP_SYS_ADMIN))||ipcbus_kcall_nfiles(call))return -EACCES;
	if(!profile_request(request,&kind,&handle,&serial))return -EINVAL;
	conn=hci_conn_lookup_handle(m->hdev,handle);
	if(!conn||conn->closed||conn->serial!=serial){hci_conn_put(conn);return -ENOTCONN;}
	r=bt_profile_channel_open(conn,kind,call,&fo);
	if(!r)r=bt_profile_channel_mtu(fo,&imtu,&omtu);
	if(!r){
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,0);
		ipcbus_write_key(&writer,"imtu");ipcbus_write_int(&writer,imtu);
		ipcbus_write_key(&writer,"omtu");ipcbus_write_int(&writer,omtu);
		ipcbus_write_map_end(&writer);
		r=ipcbus_writer_finish(&writer,&answer,&length);
		if(!r)r=ipcbus_kcall_reply_stage(call,answer,length,&fo,1);
		if(!r)ipcbus_kcall_reply_commit(call);
		ipcbus_writer_fini(&writer);
	}
	if(fo)file_unref(fo);
	hci_conn_put(conn);
	return -r;
}
static int snapshot_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_SNAPSHOT);}
static int keys_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_KEYS);}
static int resolve_call(ipcbus_kcall*c,void*m){return submit_call(c,m,JOB_RESOLVE);}

int hci_mgmt_init(struct hci_dev*hdev){
	struct hci_mgmt*m=zalloc(sizeof(*m));
	int r=ENOMEM;
	if(!m)return r;
	m->hdev=hdev;m->tail=&m->head;spinlock_init(&m->lock);
	INIT_WORK(&m->work,mgmt_work);INIT_DELAYED_WORK(&m->timeout,timeout_work);
	if(!(m->wq=alloc_ordered_workqueue("hci-management",0)))goto fail;
	hdev->mgmt=m;
	if((r=ipcbus_kchannel_create(hdev->path,"Events",&m->events)))goto fail;
	if((r=ipcbus_kchannel_create(hdev->path,"NewKey",&m->new_key)))goto fail;
	if((r=ipcbus_kchannel_set_perm(m->events,0,0,0600,NULL,0))||
		(r=ipcbus_kchannel_set_perm(m->new_key,0,0,0600,NULL,0)))goto fail;
	const char*names[]={"Connect","Disconnect","Pair","UserConfirmReply","LoadLinkKeys","LoadLTKs","ConnectProfile","OpenProfileChannel","GetConnections","GetKeys","ResolveAddress"};
	ipcbus_kmethod_fn methods[]={connect_call,disconnect_call,pair_call,confirm_call,load_call,load_call,profile_call,profile_channel_call,snapshot_call,keys_call,resolve_call};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		r=ipcbus_kmethod_create_group(hdev->path,names[i],0,0,0700,methods[i],m,&m->methods[i]);
		if(r)goto fail;
	}
	queue_delayed_work(m->wq,&m->timeout,1000);
	return 0;
fail:
	if(hdev->mgmt)hci_mgmt_cleanup(hdev);
	else free(m);
	return r;
}

void hci_mgmt_disable(struct hci_dev*hdev){
	struct hci_mgmt*m=hdev->mgmt;
	if(!m)return;
	for(unsigned i=0;i<ARRAY_SIZE(m->methods);i++){ipcbus_kmethod_destroy(m->methods[i]);m->methods[i]=NULL;}
}

void hci_mgmt_flush(struct hci_dev*hdev){if(hdev->mgmt)flush_workqueue(hdev->mgmt->wq);}

void hci_mgmt_cleanup(struct hci_dev*hdev){
	struct hci_mgmt*m=hdev->mgmt;
	if(!m)return;
	hci_mgmt_disable(hdev);
	mutex_lock_uninterruptible(&hdev->conn_lock);
	hdev->mgmt=NULL;
	uintn_t flags=spinlock_lock_irqsave(&m->lock);m->disabled=true;spinlock_unlock_irqrestore(&m->lock,flags);
	mutex_unlock(&hdev->conn_lock);
	cancel_delayed_work_sync(&m->timeout);flush_work(&m->work);
	destroy_workqueue(m->wq);
	ipcbus_kchannel_destroy(m->events);ipcbus_kchannel_destroy(m->new_key);
	bt_crypto_zero(m,sizeof(*m));free(m);
}
