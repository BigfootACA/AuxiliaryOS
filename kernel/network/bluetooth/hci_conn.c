/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<kernel/bluetooth/hci_core.h>
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/bluetooth/profile.h>

static uint64_t connection_serial;

static void conn_free(struct kref*ref){
	struct hci_conn*conn=container_of(ref,struct hci_conn,ref);
	struct hci_dev*hdev=conn->hdev;
	hci_mgmt_conn_free(conn);
	l2cap_conn_free(conn);
	smp_free(conn->smp);
	free(conn);
	hci_free_dev(hdev);
}

static void conn_release(struct kref*ref){
	conn_free(ref);
}

void hci_conn_put(struct hci_conn*conn){if(conn)kref_put(&conn->ref,conn_release);}

int hci_conn_complete_ext(struct hci_dev*hdev,uint16_t handle,const bdaddr_t*dst,bool le,uint8_t type,uint8_t role){
	struct hci_conn*conn;
	int r;
	if(!hdev||handle>0x0eff)return EINVAL;
	if(!(conn=zalloc(sizeof(*conn))))return ENOMEM;
	conn->hdev=hdev;
	conn->handle=handle;
	conn->dst=*dst;
	conn->le=le;
	conn->dst_type=type;conn->role=role;
	kref_init(&conn->ref);
	mutex_init(&conn->profile_lock,"bluetooth-profile");
	if((r=l2cap_conn_add(conn))){free(conn);return r;}
	if((r=hci_mgmt_conn_init(conn))){l2cap_conn_free(conn);free(conn);return r;}
	conn->l2cap->incoming=bt_profile_incoming;
	if((r=mutex_lock(&hdev->tx_lock))){hci_mgmt_conn_free(conn);l2cap_conn_free(conn);free(conn);return r;}
	if((r=mutex_lock(&hdev->conn_lock))){mutex_unlock(&hdev->tx_lock);hci_mgmt_conn_free(conn);l2cap_conn_free(conn);free(conn);return r;}
	conn->serial=__atomic_add_fetch(&connection_serial,1,__ATOMIC_RELAXED);
	r=!hdev->mgmt||hdev->unregistering?-ENODEV:idr_alloc(&hdev->conn_hash,conn,handle,handle+1,GFP_KERNEL);
	if(r>=0){kref_get(&hdev->ref);conn->l2cap->fixed_recv=hci_mgmt_fixed;hci_mgmt_link(conn,true);r=0;}
	else{r=-r;hci_mgmt_conn_free(conn);l2cap_conn_free(conn);free(conn);}
	mutex_unlock(&hdev->conn_lock);
	mutex_unlock(&hdev->tx_lock);
	return r;
}

int hci_conn_complete(struct hci_dev*hdev,uint16_t handle,const bdaddr_t*dst,bool le){
	return hci_conn_complete_ext(hdev,handle,dst,le,0,0);
}

struct hci_conn*hci_conn_lookup_handle(struct hci_dev*hdev,uint16_t handle){
	struct hci_conn*conn;
	if(mutex_lock(&hdev->conn_lock))return NULL;
	conn=idr_find(&hdev->conn_hash,handle);
	if(conn&&!kref_get_unless_zero(&conn->ref))conn=NULL;
	mutex_unlock(&hdev->conn_lock);
	return conn;
}

void hci_conn_del(struct hci_dev*hdev,uint16_t handle){
	mutex_lock_uninterruptible(&hdev->tx_lock);
	mutex_lock_uninterruptible(&hdev->conn_lock);
	struct hci_conn*conn=idr_remove(&hdev->conn_hash,handle);
	if(conn){hci_acl_conn_del(conn);hci_mgmt_link(conn,false);}
	mutex_unlock(&hdev->conn_lock);
	mutex_unlock(&hdev->tx_lock);
	hci_conn_put(conn);
}

void hci_conn_hash_flush(struct hci_dev*hdev){
	mutex_lock_uninterruptible(&hdev->tx_lock);
	mutex_lock_uninterruptible(&hdev->conn_lock);
	int id=0;
	struct hci_conn*conn;
	while((conn=idr_get_next(&hdev->conn_hash,&id))){
		idr_remove(&hdev->conn_hash,id);
		hci_acl_conn_del(conn);
		hci_mgmt_link(conn,false);
		mutex_unlock(&hdev->conn_lock);
		hci_conn_put(conn);
		mutex_lock_uninterruptible(&hdev->conn_lock);
	}
	mutex_unlock(&hdev->conn_lock);
	mutex_unlock(&hdev->tx_lock);
}
