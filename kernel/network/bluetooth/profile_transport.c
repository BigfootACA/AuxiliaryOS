/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bluetooth-profile-transport"
#include<defines.h>
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<kernel/bluetooth/profile_transport.h>
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/task.h>
#include<kernel/security/commoncap.h>
#include<kernel/time/timer.h>

#define BT_PROFILE_RX_CHANNELS 4U
#define BT_PROFILE_RX_BYTES (16U*1024U)
#define BT_PROFILE_OPEN_TIMEOUT 3000U

#ifdef CONFIG_FULL_SELFTEST
static void(*profile_test_hook)(struct hci_conn*conn);
static unsigned profile_test_live;
static unsigned profile_test_releases;
static unsigned profile_test_bad_put;
static void*profile_test_released[128];
static unsigned profile_test_released_count;

void bt_profile_channel_test_set_hook(void(*hook)(struct hci_conn*conn)){
	profile_test_hook=hook;
}

unsigned bt_profile_channel_test_live(void){
	return __atomic_load_n(&profile_test_live,__ATOMIC_ACQUIRE);
}

unsigned bt_profile_channel_test_releases(void){
	return __atomic_load_n(&profile_test_releases,__ATOMIC_ACQUIRE);
}

unsigned bt_profile_channel_test_bad_put(void){
	return __atomic_load_n(&profile_test_bad_put,__ATOMIC_ACQUIRE);
}

void bt_profile_channel_test_reap(void){
	for(unsigned i=0;i<profile_test_released_count;i++)free(profile_test_released[i]);
	profile_test_released_count=0;
}

#endif

struct bt_profile_channel{
	struct kref ref;
	struct hci_conn*conn;
	struct l2cap_chan*chan;
	struct file*file;
	enum bt_profile_channel_kind kind;
	uint16_t psm;
	spinlock lock;
	wait_queue read_wait,write_wait;
	completion configured;
	struct sk_buff_head rx;
	unsigned rx_bytes;
	int error;
	bool dead,owner_bound,l2cap_ref_held;
#ifdef CONFIG_FULL_SELFTEST
	bool test_released;
#endif
	uint64_t owner_bus;
	uid_t owner_uid;
	pid_t owner_tgid;
	uint8_t owner_role;
	char owner_unit[64];
	ipcbus_kwatch*watch;
};

#ifdef CONFIG_FULL_SELFTEST
void bt_profile_channel_test_clear_owner(file*fo){
	struct bt_profile_channel*c=fo?fo->private:NULL;
	if(!c)return;
	c->owner_bound=false;c->owner_bus=0;
}
#endif

static uint16_t channel_psm(enum bt_profile_channel_kind kind){
	switch(kind){
	case BT_PROFILE_CHANNEL_SDP:return L2CAP_PSM_SDP;
	case BT_PROFILE_CHANNEL_SIGNAL:case BT_PROFILE_CHANNEL_MEDIA:return L2CAP_PSM_AVDTP;
	default:return 0;
	}
}

static bool channel_readable(const struct bt_profile_channel*c){
	return c->kind!=BT_PROFILE_CHANNEL_MEDIA;
}

static void channel_purge_locked(struct bt_profile_channel*c){
	struct sk_buff*skb;
	while((skb=__skb_dequeue(&c->rx)))kfree_skb(skb);
	c->rx_bytes=0;
}

static void channel_revoke(struct bt_profile_channel*c,int error);

static void channel_release(struct kref*ref){
	struct bt_profile_channel*c=container_of(ref,struct bt_profile_channel,ref);
#ifdef CONFIG_FULL_SELFTEST
	__atomic_store_n(&c->test_released,true,__ATOMIC_RELEASE);
#endif
	if(c->watch){ipcbus_kwatch_cancel(c->watch);c->watch=NULL;}
	if(c->conn){hci_conn_put(c->conn);c->conn=NULL;}
	spinlock_lock(&c->lock);channel_purge_locked(c);spinlock_unlock(&c->lock);
#ifdef CONFIG_FULL_SELFTEST
	__atomic_sub_fetch(&profile_test_live,1,__ATOMIC_RELEASE);
	__atomic_add_fetch(&profile_test_releases,1,__ATOMIC_RELEASE);
	if(profile_test_released_count<ARRAY_SIZE(profile_test_released))
		profile_test_released[profile_test_released_count++]=c;
	return;
#endif
	free(c);
}

static void channel_put(struct bt_profile_channel*c){
	if(!c)return;
#ifdef CONFIG_FULL_SELFTEST
	if(__atomic_load_n(&c->test_released,__ATOMIC_ACQUIRE)){
		__atomic_add_fetch(&profile_test_bad_put,1,__ATOMIC_RELEASE);return;
	}
#endif
	kref_put(&c->ref,channel_release);
}

static void channel_drop_l2cap_ref(struct bt_profile_channel*c){
	bool put=false;
	if(!c)return;
	spinlock_lock(&c->lock);
	if(c->l2cap_ref_held){
		c->l2cap_ref_held=false;
		put=true;
	}
	spinlock_unlock(&c->lock);
	if(put)channel_put(c);
}

static void channel_remove_conn(struct bt_profile_channel*c){
	struct hci_conn*conn=c->conn;
	bool removed=false;
	if(!conn)return;
	mutex_lock_uninterruptible(&conn->profile_lock);
	if(conn->profile_channels[c->kind]==c){
		conn->profile_channels[c->kind]=NULL;
		removed=true;
	}
	mutex_unlock(&conn->profile_lock);
	if(removed)channel_put(c);
}

static void channel_bus_gone(uint64_t bus,void*priv){
	struct bt_profile_channel*c=priv;
	(void)bus;
	channel_revoke(c,ECONNRESET);
}

static bool channel_owner_allowed(const struct bt_profile_channel*c){
	task*t=task_current();
	if(!c->owner_bound||!c->owner_bus)return false;
	if(!t||t->euid!=c->owner_uid||t->tgid!=c->owner_tgid)return false;
	if(c->owner_role==AUX_ROLE_SERVICE&&
		(t->aux_role!=AUX_ROLE_SERVICE||strcmp(t->aux_role_unit,c->owner_unit)))return false;
	if(c->owner_role==AUX_ROLE_ADMIN&&!task_is_full_admin(t,NS_CAP_SYS_ADMIN))return false;
	return true;
}

static void channel_revoke(struct bt_profile_channel*c,int error){
	struct l2cap_chan*chan=NULL;
	bool changed=false;
	if(!c)return;
	spinlock_lock(&c->lock);
	if(!c->dead){
		c->dead=true;c->error=error?:ENOTCONN;changed=true;
		channel_purge_locked(c);
	}
	chan=c->chan;
	spinlock_unlock(&c->lock);
	if(!changed)return;
	wait_queue_wake(&c->read_wait);wait_queue_wake(&c->write_wait);complete(&c->configured);
	if(chan&&chan->listed)l2cap_chan_close(chan);
}

static void channel_state_change(struct l2cap_chan*chan,int error){
	struct bt_profile_channel*c=chan?chan->data:NULL;
	if(!c)return;
	if(error){channel_revoke(c,error);return;}
	spinlock_lock(&c->lock);
	bool ready=!c->dead&&chan->state==L2CAP_CONNECTED;
	spinlock_unlock(&c->lock);
	if(ready){
		complete(&c->configured);
		wait_queue_wake(&c->write_wait);
	}
}

static void channel_recv(struct l2cap_chan*chan,struct sk_buff*skb){
	struct bt_profile_channel*c=chan?chan->data:NULL;
	bool overflow=false,queued=false;
	if(!c){kfree_skb(skb);return;}
	spinlock_lock(&c->lock);
	if(c->dead){}
	else if(c->rx.qlen>=BT_PROFILE_RX_CHANNELS||skb->len>BT_PROFILE_RX_BYTES-c->rx_bytes)
		overflow=true;
	else{__skb_queue_tail(&c->rx,skb);c->rx_bytes+=skb->len;queued=true;}
	spinlock_unlock(&c->lock);
	if(!queued&&!overflow)kfree_skb(skb);
	if(overflow){kfree_skb(skb);channel_revoke(c,ENOBUFS);}
	else if(queued)wait_queue_wake(&c->read_wait);
}

static void channel_l2cap_release(struct l2cap_chan*chan){
	struct bt_profile_channel*c=chan?chan->data:NULL;
	channel_drop_l2cap_ref(c);
}

static const struct l2cap_ops channel_ops={
	.recv=channel_recv,
	.state_change=channel_state_change,
	.release=channel_l2cap_release,
};

static int channel_read(file*fo,void*buffer,size_t length,size_t*reads,off_t*pos){
	struct bt_profile_channel*c=fo?fo->private:NULL;
	struct sk_buff*skb=NULL;
	bool consumed=false;
	int r=0;
	(void)pos;
	if(reads)*reads=0;
	if(!c||!buffer)RET(EINVAL);
	if(!channel_owner_allowed(c))RET(EACCES);
	if(!channel_readable(c))RET(ENOTSUP);
	if(!length)return 0;
	spinlock_lock(&c->lock);
	for(;;){
		skb=skb_peek(&c->rx);
		if(skb)break;
		if(c->dead){r=c->error?:ENOTCONN;break;}
		if(has_bit(fo->flags,FILE_NONBLOCK)){r=EAGAIN;break;}
		if((r=wait_queue_wait_guarded(&c->read_wait,&c->lock))!=0)break;
	}
	if(!r&&skb){
		if(length<skb->len)r=EMSGSIZE;
		else{
			skb=__skb_dequeue(&c->rx);c->rx_bytes-=skb->len;
			memcpy(buffer,skb->data,skb->len);
			if(reads)*reads=skb->len;
			consumed=true;
		}
	}
	spinlock_unlock(&c->lock);
	if(skb&&consumed)kfree_skb(skb);
	if(r)RET(r);
	return 0;
}

static int channel_write(file*fo,const void*buffer,size_t length,size_t*writes,off_t*pos){
	struct bt_profile_channel*c=fo?fo->private:NULL;
	struct l2cap_chan*chan;
	int r;
	(void)pos;
	if(writes)*writes=0;
	if(!c||(!buffer&&length))RET(EINVAL);
	if(!channel_owner_allowed(c))RET(EACCES);
	spinlock_lock(&c->lock);
	if(c->dead)r=c->error?:ENOTCONN;
	else if(!c->chan||c->chan->state!=L2CAP_CONNECTED)r=ENOTCONN;
	else if(length>c->chan->omtu)r=EMSGSIZE;
	else{chan=c->chan;r=0;}
	spinlock_unlock(&c->lock);
	if(r)RET(r);
	r=l2cap_chan_send(chan,buffer,length);
	if(r==ENOBUFS)r=EAGAIN;
	if(!r&&writes)*writes=length;
	if(r)RET(r);
	return 0;
}

static uint32_t channel_poll(file*fo,poll_table*table){
	struct bt_profile_channel*c=fo?fo->private:NULL;
	uint32_t mask=0;
	if(!c)return POLLNVAL;
	if(!channel_owner_allowed(c))return POLLERR;
	if(channel_readable(c))poll_wait_key(fo,&c->read_wait,table,POLLIN|POLLHUP|POLLERR);
	poll_wait_key(fo,&c->write_wait,table,POLLOUT|POLLERR|POLLHUP);
	spinlock_lock(&c->lock);
	if(c->dead)mask|=POLLHUP|POLLERR;
	else{
		if(channel_readable(c)&&c->rx.qlen)mask|=POLLIN|POLLRDNORM;
		if(c->chan&&c->chan->state==L2CAP_CONNECTED&&c->conn->hdev->acl_q.qlen<128)
			mask|=POLLOUT|POLLWRNORM;
	}
	spinlock_unlock(&c->lock);
	return mask;
}

static int channel_file_close(file*fo){
	struct bt_profile_channel*c=fo?fo->private:NULL;
	struct l2cap_chan*chan=NULL;
	if(!c)return 0;
	fo->private=NULL;
	channel_revoke(c,ENOTCONN);channel_remove_conn(c);
	spinlock_lock(&c->lock);chan=c->chan;c->chan=NULL;spinlock_unlock(&c->lock);
	if(chan){l2cap_chan_close(chan);l2cap_chan_put(chan);}
	channel_put(c);
	return 0;
}

static int channel_pos(file*fo,off_t pos){(void)fo;(void)pos;RET(ESPIPE);}
static int channel_get_pos(file*fo,off_t*pos){(void)fo;if(pos)*pos=0;RET(ESPIPE);}
static int channel_get_size(file*fo,size_t*size){(void)fo;if(size)*size=0;RET(ESPIPE);}

static const file_operations channel_file_ops={
	.close=channel_file_close,
	.read=channel_read,
	.write=channel_write,
	.poll=channel_poll,
	.set_pos=channel_pos,
	.get_pos=channel_get_pos,
	.get_size=channel_get_size,
};

static int channel_bind_owner(struct bt_profile_channel*c,ipcbus_kcall*call){
	uid_t uid;
	ipcbus_kread read;
	if(!call)return EACCES;
	ipcbus_kcall_creds(call,&uid,NULL);ipcbus_kcall_read(call,&read);
	if(!read.bus)return EINVAL;
	c->owner_bound=true;c->owner_bus=read.bus;c->owner_uid=uid;c->owner_tgid=read.tgid;
	c->owner_role=ipcbus_kcall_role(call);
	if(c->owner_role==AUX_ROLE_SERVICE){
		task*t=task_current();
		if(!t||strcmp(t->aux_role_unit,"bluetoothd"))return EACCES;
		strlcpy(c->owner_unit,t->aux_role_unit,sizeof(c->owner_unit));
	}else if(c->owner_role==AUX_ROLE_ADMIN&&!task_is_full_admin(task_current(),NS_CAP_SYS_ADMIN))return EACCES;
	int r=ipcbus_kcall_watch_bus(call,channel_bus_gone,c,&c->watch);
	return r;
}

int bt_profile_channel_open(struct hci_conn*conn,
	enum bt_profile_channel_kind kind,ipcbus_kcall*owner,file**out){
	struct bt_profile_channel*c=NULL;
	struct l2cap_chan*chan=NULL;
	file*fo=NULL;
	uint16_t psm;
	int r;
	if(out)*out=NULL;
	if(!conn||!out||kind>=BT_PROFILE_CHANNEL_COUNT)return EINVAL;
	if(conn->le)return EOPNOTSUPP;
	if(!(psm=channel_psm(kind)))return EINVAL;
	if(!(c=zalloc(sizeof(*c))))return ENOMEM;
#ifdef CONFIG_FULL_SELFTEST
	__atomic_add_fetch(&profile_test_live,1,__ATOMIC_ACQUIRE);
#endif
	kref_init(&c->ref);c->conn=conn;c->kind=kind;c->psm=psm;
	spinlock_init(&c->lock);c->read_wait=(wait_queue)wait_queue_initiator("bluetooth-profile-read");
	c->write_wait=(wait_queue)wait_queue_initiator("bluetooth-profile-write");
	completion_init(&c->configured,"bluetooth-profile-config");skb_queue_head_init(&c->rx);
	kref_get(&conn->ref);
	if((r=channel_bind_owner(c,owner)))goto fail;
#ifdef CONFIG_FULL_SELFTEST
	if(profile_test_hook)profile_test_hook(conn);
#endif
	mutex_lock_uninterruptible(&conn->profile_lock);
	if(conn->closed)r=ENOTCONN;
	else if(conn->security_failed||!conn->encrypted||
		(conn->require_mitm&&!conn->authenticated))r=EACCES;
	else if(conn->profile_channels[kind])r=EBUSY;
	else{conn->profile_channels[kind]=c;kref_get(&c->ref);r=0;}
	mutex_unlock(&conn->profile_lock);
	if(r)goto fail;
	if(!(fo=file_new())){r=ENOMEM;goto fail_link;}
	fo->type=FILE_SOCKET;fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=FILE_RW|FILE_NONBLOCK;
	if(kind==BT_PROFILE_CHANNEL_MEDIA)fo->flags=FILE_WRITE|FILE_NONBLOCK;
	fo->ops=&channel_file_ops;fo->private=c;c->file=fo;
	/* The L2CAP release callback owns this reference on every outcome. */
	kref_get(&c->ref);
	spinlock_lock(&c->lock);c->l2cap_ref_held=true;spinlock_unlock(&c->lock);
	if(!(chan=l2cap_chan_connect(conn,psm,&channel_ops,c))){r=errno?:ENOMEM;goto fail_file;}
	c->chan=chan;
	if((r=wait_for_completion_timeout(&c->configured,BT_PROFILE_OPEN_TIMEOUT))!=0){
		if(r==ETIMEDOUT)r=ETIMEDOUT;
		else r=ENOTCONN;
		goto fail_file;
	}
	spinlock_lock(&c->lock);r=c->dead?c->error:0;spinlock_unlock(&c->lock);
	if(r)goto fail_file;
	mutex_lock_uninterruptible(&conn->profile_lock);
	if(conn->closed||conn->security_failed||!conn->encrypted||
		(conn->require_mitm&&!conn->authenticated))r=EACCES;
	mutex_unlock(&conn->profile_lock);
	if(r)goto fail_file;
	*out=fo;return 0;
fail_file:
	if(fo){fo->private=NULL;file_unref(fo);fo=NULL;}
	if(chan){spinlock_lock(&c->lock);if(c->chan==chan)c->chan=NULL;spinlock_unlock(&c->lock);
		l2cap_chan_close(chan);l2cap_chan_put(chan);chan=NULL;}
	else channel_drop_l2cap_ref(c);
fail_link:
	channel_revoke(c,r?:ENOTCONN);channel_remove_conn(c);
fail:
	if(c)channel_put(c);
	return r?:ENOMEM;
}

int bt_profile_channel_mtu(file*fo,uint16_t*imtu,uint16_t*omtu){
	struct bt_profile_channel*c=fo?fo->private:NULL;
	if(!c||!imtu||!omtu)return EINVAL;
	spinlock_lock(&c->lock);
	if(c->dead){int r=c->error?:ENOTCONN;spinlock_unlock(&c->lock);return r;}
	if(!c->chan){spinlock_unlock(&c->lock);return ENOTCONN;}
	*imtu=c->chan->imtu;*omtu=c->chan->omtu;
	spinlock_unlock(&c->lock);
	return 0;
}

void bt_profile_channel_close(struct hci_conn*conn,int error){
	if(!conn)return;
	for(unsigned i=0;i<BT_PROFILE_CHANNEL_COUNT;i++){
		struct bt_profile_channel*c=NULL;
		mutex_lock_uninterruptible(&conn->profile_lock);
		if((c=conn->profile_channels[i]))kref_get(&c->ref);
		mutex_unlock(&conn->profile_lock);
		if(!c)continue;
		channel_revoke(c,error?:ENOTCONN);channel_remove_conn(c);channel_put(c);
	}
}

void bt_profile_channel_security_lost(struct hci_conn*conn,int error){
	if(!conn)return;
	mutex_lock_uninterruptible(&conn->profile_lock);
	conn->security_failed=true;
	conn->encrypted=false;
	conn->authenticated=false;
	conn->pairing=false;
	mutex_unlock(&conn->profile_lock);
	bt_profile_channel_close(conn,error);
}

unsigned bt_profile_channel_count(struct hci_conn*conn){
	unsigned count=0;
	if(!conn)return 0;
	mutex_lock_uninterruptible(&conn->profile_lock);
	for(unsigned i=0;i<BT_PROFILE_CHANNEL_COUNT;i++)if(conn->profile_channels[i])count++;
	mutex_unlock(&conn->profile_lock);
	return count;
}
