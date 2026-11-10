/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "smp-test"
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>

struct peer{
	struct hci_dev*hdev;
	struct bt_ecc*ecc;
	uint8_t public[64],host[64],na[16],nb[16],dh[32],mac[16],ltk[16];
	uint8_t preq[7],pres[7],host_confirm[16],tk[16];
	uint8_t bond[16],irk[16];
	bdaddr_t addr;
	unsigned handle,encrypted,dhchecks,failed,confirmations;
	unsigned mode,round,passkey;
	uint8_t response[6];
	bool override;
	bool corrupt,classic;
	completion encryption_sent;
};
static unsigned passed,failed;
static bool check(bool good,const char*text){if(good)passed++;else failed++,log_error("FAIL: %s",text);return good;}

static int peer_smp(struct peer*t,uint8_t code,const uint8_t*data,unsigned len){
	uint8_t packet[80];
	bt_put_le16(packet,t->handle|0x2000);bt_put_le16(packet+2,len+5);
	bt_put_le16(packet+4,len+1);bt_put_le16(packet+6,L2CAP_CID_SMP);
	packet[8]=code;memcpy(packet+9,data,len);
	return hci_vhci_recv(t->hdev,HCI_ACLDATA_PKT,packet,len+9);
}

static int complete_command(struct peer*t,uint16_t opcode){uint8_t ok=0;return hci_vhci_cmd_complete(t->hdev,opcode,1,&ok,1);}

static int controller_send(struct hci_dev*hdev,const struct sk_buff*skb,void*arg){
	struct peer*t=arg;
	if(hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT){
		if(skb->len<9||bt_get_le16(skb->data+6)!=L2CAP_CID_SMP)return EPROTO;
		const uint8_t*p=skb->data+8;
		unsigned len=skb->len-8;
		uint8_t response[16];
		int r=0;
		switch(p[0]){
			case 1:
				{
					uint8_t pres[]={t->mode==3?4:t->mode?2:1,0,t->mode>=2?5:0x0d,16,0,t->mode>=2?3:0};
					if(t->override)memcpy(pres,t->response,6);
					memcpy(t->preq,p,7);t->pres[0]=2;memcpy(t->pres+1,pres,6);
					r=len==7?peer_smp(t,2,pres,6):EPROTO;break;
				}
			case 3:
				{
					if(len!=17||!t->mode)return EPROTO;
					memcpy(t->host_confirm,p+1,16);
					struct hci_conn*c=hci_conn_lookup_handle(hdev,t->handle);
					if(!c||!c->smp){hci_conn_put(c);return EPROTO;}
					t->passkey=c->smp->passkey;hci_conn_put(c);bt_put_le32(t->tk,t->passkey);
					memset(t->nb,0x67+t->round,16);
					if(t->mode>=2)r=smp_c1(t->tk,t->nb,t->preq,t->pres,0,&hdev->bdaddr,0,&t->addr,response);
					else r=smp_f4(t->public,t->host,t->nb,0x80|((t->passkey>>t->round)&1),response);
					if(!r)r=peer_smp(t,3,response,16);
					break;
				}
			case 12:
				if(len!=65)return EPROTO;
				memcpy(t->host,p+1,64);
				if((r=bt_ecc_dhkey(t->ecc,t->host,t->dh)))break;
				if((r=peer_smp(t,12,t->public,64)))break;
				if(t->mode)break;
				if((r=smp_f4(t->public,t->host,t->nb,0,response)))break;
				if(t->corrupt)response[0]^=1;
				r=peer_smp(t,3,response,16);break;
			case 4:
				if(len!=17)return EPROTO;
				memcpy(t->na,p+1,16);
				if(t->mode){
					if(t->mode>=2)r=smp_c1(t->tk,t->na,t->preq,t->pres,0,&hdev->bdaddr,0,&t->addr,response);
					else r=smp_f4(t->host,t->public,t->na,0x80|((t->passkey>>t->round)&1),response);
					if(r||!bt_crypto_equal(response,t->host_confirm,16))return EACCES;
					if(t->mode>=2&&(r=smp_s1(t->tk,t->nb,t->na,t->ltk)))break;
					t->round++;
				}
				r=peer_smp(t,4,t->nb,16);break;
			case 13:
				{
					if(len!=17)return EPROTO;
					uint8_t a[7],b[7],zero[16]={0},io[]={t->preq[1],t->preq[2],t->preq[3]};
					if(t->mode)bt_put_le32(zero,t->passkey);
					memcpy(a,&hdev->bdaddr,6);a[6]=0;memcpy(b,&t->addr,6);b[6]=0;
					if((r=smp_f5(t->dh,t->na,t->nb,a,b,t->mac,t->ltk)))break;
					if((r=smp_f6(t->mac,t->na,t->nb,zero,io,a,b,response)))break;
					if(!bt_crypto_equal(response,p+1,16))return EACCES;
					t->dhchecks++;
					io[0]=t->pres[1];io[1]=t->pres[2];io[2]=t->pres[3];
					if((r=smp_f6(t->mac,t->nb,t->na,zero,io,b,a,response)))break;
					r=peer_smp(t,13,response,16);break;
				}
			case 5:t->failed++;break;
			default:return EPROTO;
		}
		uint8_t credits[]={1,t->handle,t->handle>>8,1,0};
		return r?:hci_vhci_event(hdev,0x13,credits,sizeof(credits));
	}
	if(skb->len<3)return EPROTO;
	uint16_t op=bt_get_le16(skb->data);
	const uint8_t*p=skb->data+3;
	if(op==0x2019){
		bool restored=t->mode>=2&&t->encrypted;
		if(skb->len!=31||!bt_crypto_equal(p+12,restored?t->bond:t->ltk,16))return EACCES;
		if(restored&&(bt_get_le16(p+10)!=0x1234||p[2]!=0x89))return EACCES;
		t->encrypted++;
		complete(&t->encryption_sent);
		uint8_t event[]={0,t->handle,t->handle>>8,1};
		int r=complete_command(t,op);
		if(!r)r=hci_vhci_event(hdev,8,event,sizeof(event));
		if(!r&&t->mode>=2&&!restored){
			uint8_t master[10]={0x34,0x12},identity[7]={0};memset(master+2,0x89,8);memcpy(identity+1,&t->addr,6);
			if(!(r=peer_smp(t,6,t->bond,16))&&!(r=peer_smp(t,7,master,10))&&!(r=peer_smp(t,8,t->irk,16)))r=peer_smp(t,9,identity,7);
		}
		return r;
	}
	if(op==0x0411){int r=complete_command(t,op);return r?:hci_vhci_event(hdev,0x31,&t->addr,6);}
	if(op==0x042b){
		uint8_t event[10];memcpy(event,&t->addr,6);bt_put_le32(event+6,123456);
		int r=complete_command(t,op);return r?:hci_vhci_event(hdev,0x33,event,10);
	}
	if(op==0x042c){
		t->confirmations++;
		uint8_t event[23];memcpy(event,&t->addr,6);memset(event+6,0x55,16);event[22]=5;
		int r=complete_command(t,op);
		if(!r)r=hci_vhci_event(hdev,0x18,event,23);
		uint8_t auth[]={0,t->handle,t->handle>>8};
		return r?:hci_vhci_event(hdev,6,auth,3);
	}
	if(op==0x0413){
		t->encrypted++;
		complete(&t->encryption_sent);
		uint8_t event[]={0,t->handle,t->handle>>8,1};
		int r=complete_command(t,op);return r?:hci_vhci_event(hdev,8,event,4);
	}
	return ENOSYS;
}

static const struct hci_vhci_ops controller={.send=controller_send};

static int call(ipcbus_kconn*bus,struct hci_conn*conn,const char*name,bool confirm,bool mitm){
	uint64_t buffer[32],reply[8];
	ipcbus_writer w;
	const void*data;size_t len,outlen;int status;
	if(!conn)return ENOTCONN;
	ipcbus_writer_init(&w,buffer,sizeof(buffer));ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Handle");ipcbus_write_int(&w,conn->handle);
	ipcbus_write_key(&w,"Connection");ipcbus_write_int(&w,conn->serial);
	ipcbus_write_key(&w,confirm?"Accept":"MITM");ipcbus_write_bool(&w,confirm||mitm);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(bus,conn->hdev->path,name,data,len,reply,sizeof(reply),&outlen,&status,0);
	ipcbus_writer_fini(&w);return r?:status<0?-status:status;
}

static void drain(struct hci_dev*hdev){
	for(unsigned i=0;i<12;i++){flush_work(&hdev->acl_work);flush_work(&hdev->rx_work);hci_mgmt_flush(hdev);}
}

static void test_pair(bool classic,bool corrupt,unsigned mode){
	struct peer*t=zalloc(sizeof(*t));
	struct hci_conn*conn=NULL;
	ipcbus_kconn*bus=NULL;
	if(!check(t!=NULL,"allocate a scripted pairing peer"))return;
	completion_init(&t->encryption_sent,"pairing-test-encryption");
	t->handle=11;t->addr=(bdaddr_t){{6,5,4,3,2,1}};t->classic=classic;t->corrupt=corrupt;
	bool noauth=mode==4;
	t->mode=noauth?0:mode;
	if(noauth){uint8_t response[]={3,0,9,16,0,0};t->override=true;memcpy(t->response,response,6);}
	memset(t->nb,0x67,16);
	memset(t->bond,0x44,16);memset(t->irk,0x77,16);
	t->ecc=bt_ecc_create(t->public);
	if(!check(t->ecc!=NULL,"generate the peer's independent P-256 identity"))goto done;
	t->hdev=hci_vhci_create(&controller,t);
	if(!check(t->hdev&&!hci_set_powered(t->hdev,true),"initialize the pairing transport"))goto done;
	if(!check(!ipcbus_kconn_create(0,&bus),"open the root pairing management client"))goto done;
	if(!check(!hci_conn_complete(t->hdev,t->handle,&t->addr,!classic),"establish the pairing link"))goto done;
	conn=hci_conn_lookup_handle(t->hdev,t->handle);
	check(!call(bus,conn,"Pair",false,!noauth),"ipcbus Pair starts controller-confirmed pairing work");
	drain(t->hdev);
	if(corrupt){
		check(conn->smp&&conn->smp->phase==SMP_FAILED&&!t->encrypted&&t->failed,
			"a forged peer confirmation aborts before encryption or bonding");
		goto done;
	}
	if(!t->mode){
		if(classic)check(conn->confirm_pending&&!t->encrypted,"BR/EDR SSP waits for explicit numeric confirmation");
		else check(conn->smp&&conn->smp->phase==SMP_WAIT_USER&&!t->encrypted,"LE Secure Connections waits for numeric confirmation");
		check(!call(bus,conn,"UserConfirmReply",true,true),"the agent confirms through the same root-only ipcbus interface");
	}
	check(!selftest_wait_completion(&t->encryption_sent),"the controller receives the encryption request before checking completion");
	drain(t->hdev);
	if(!conn->encrypted)log_error("pairing state: mode=%u classic=%u phase=%u rounds=%u dhchecks=%u",mode,classic,
		conn->smp?conn->smp->phase:0,t->round,t->dhchecks);
	check(conn->encrypted&&t->encrypted==1,"pairing enables controller link encryption");
	if(classic)check(t->confirmations==1&&conn->authenticated,"SSP installs the authenticated controller link key");
	else check(t->dhchecks==(t->mode>=2?0U:1U)&&conn->authenticated==!noauth&&conn->smp->phase==SMP_DONE,
		"verified pairing retains the association's achieved authentication level");
	if(noauth){
		uint64_t reply[128];size_t outlen=0;int status=0;bool auth=true;
		int r=selftest_wait_call(bus,t->hdev->path,"GetKeys",NULL,0,reply,sizeof(reply),&outlen,&status,0);
		ipcbus_view keys=ipcbus_view_root(reply,outlen,NULL);
		bool valid=!r&&!status&&ipcbus_view_count(keys)==1&&
			ipcbus_view_bool(ipcbus_view_get(ipcbus_view_at(keys,0),"Authenticated"),&auth);
		check(valid&&!auth,"a permitted Just Works bond is stored as unauthenticated");
	}
	if(t->mode)check(t->round==(mode==1?20U:1U),"passkey pairing verifies every required confirmation round");
	if(t->mode>=2&&conn->smp&&conn->smp->phase==SMP_DONE){
		check(bt_crypto_equal(conn->smp->key.key,t->bond,16)&&conn->smp->key.ediv==0x1234&&conn->smp->key.has_irk,
			"legacy encrypted key distribution installs the LTK, EDIV, random and IRK");
		bdaddr_t rpa={{0,0,0,0x12,0x34,0x56}};uint8_t hash[16]={0};memcpy(hash,rpa.b+3,3);smp_e(t->irk,hash);memcpy(rpa.b,hash,3);
		char address[18];ba2str(&rpa,address);
		ipcbus_writer w;uint64_t reply[64];const void*input;size_t len,outlen;int status=0;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,address);ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,1);
		ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,true);ipcbus_write_map_end(&w);ipcbus_writer_finish(&w,&input,&len);
		int r=selftest_wait_call(bus,t->hdev->path,"ResolveAddress",input,len,reply,sizeof(reply),&outlen,&status,0);
		bool bonded=false;if(!r)ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(reply,outlen,NULL),"Bonded"),&bonded);
		check(!r&&!status&&bonded,"IRK resolution recognizes a rotated private address through ipcbus");ipcbus_writer_fini(&w);
		hci_conn_del(t->hdev,t->handle);drain(t->hdev);hci_conn_put(conn);conn=NULL;
		if(!hci_conn_complete_ext(t->hdev,t->handle,&rpa,true,1,0))conn=hci_conn_lookup_handle(t->hdev,t->handle);
		completion_reinit(&t->encryption_sent);
		check(conn&&!call(bus,conn,"Pair",false,true)&&!selftest_wait_completion(&t->encryption_sent),
			"a reconnected private-address link restores the saved LTK without a new pairing exchange");drain(t->hdev);
		check(conn&&conn->encrypted&&conn->authenticated&&!conn->smp&&t->encrypted==2,"restored encryption preserves the bond authentication level");
	}
done:
	hci_conn_put(conn);
	if(bus)ipcbus_kconn_destroy(bus);
	if(t->hdev)check(!hci_vhci_destroy(t->hdev),"pairing teardown drains jobs, keys and controller references");
	bt_ecc_free(t->ecc);bt_crypto_zero(t,sizeof(*t));free(t);
}

static void test_downgrade(uint8_t auth,uint8_t io){
	struct peer*t=zalloc(sizeof(*t));struct hci_conn*c=NULL;
	ipcbus_kconn*bus=NULL;ipcbus_ksub*keys=NULL;
	if(!check(t!=NULL,"allocate downgrade peer"))return;
	t->handle=11;t->addr=(bdaddr_t){{6,5,4,3,2,1}};t->mode=2;t->override=true;
	uint8_t response[]={io,0,auth,16,0,1};memcpy(t->response,response,6);
	completion_init(&t->encryption_sent,"downgrade-encryption");
	t->hdev=hci_vhci_create(&controller,t);
	if(!check(t->hdev&&!hci_set_powered(t->hdev,true),"start downgrade controller"))goto done;
	if(!check(!ipcbus_kconn_create(0,&bus)&&!ipcbus_kconn_subscribe(bus,t->hdev->path,"NewKey",1,&keys),"observe bond publication"))goto done;
	if(!check(!hci_conn_complete(t->hdev,11,&t->addr,true),"create downgrade link"))goto done;
	c=hci_conn_lookup_handle(t->hdev,11);
	check(!call(bus,c,"Pair",false,true),"request MITM before peer chooses its association capabilities");drain(t->hdev);
	if(c->smp&&c->smp->phase==SMP_WAIT_USER){call(bus,c,"UserConfirmReply",true,true);drain(t->hdev);}
	check(c->smp&&c->smp->phase==SMP_FAILED&&t->failed&&!t->encrypted&&!c->encrypted,
		"MITM rejects Just Works before encryption despite generic user approval");
	struct ipcbus_recv_ent events[8];size_t count=0;bool published=false;
	int r=ipcbus_kconn_recv(bus,NULL,0,events,ARRAY_SIZE(events),0,&count);
	if(!r)for(size_t i=0;i<count;i++)if(events[i].type==IPCBUS_MSG_EVENT)published=true;
	check((!r||r==EAGAIN)&&!published,"downgrade publishes no NewKey event");
done:
	hci_conn_put(c);if(keys)ipcbus_ksub_destroy(keys);if(bus)ipcbus_kconn_destroy(bus);
	if(t->hdev)check(!hci_vhci_destroy(t->hdev),"release downgrade link");
	bt_crypto_zero(t,sizeof(*t));free(t);
}

static int smp_selftest(void){
	passed=failed=0;
	test_pair(false,false,0);test_pair(false,true,0);test_pair(true,false,0);
	test_pair(false,false,1);test_pair(false,false,2);test_pair(false,false,3);
	test_pair(false,false,4);
	test_downgrade(1,1);test_downgrade(5,1);test_downgrade(9,3);test_downgrade(13,3);
	log_info("SMP and SSP self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(smp,"smp","Bluetooth SMP and SSP pairing",smp_selftest,SELFTEST_DEFAULT);
