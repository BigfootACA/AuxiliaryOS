/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "bt-peripheral-test"
#include<kernel/bluetooth/smp.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/tests/selftest.h>

struct endpoint{struct hci_dev*dev;struct endpoint*peer;uint8_t key[16];unsigned requests,rejected,accepted,refused;
	uint8_t adv[32];unsigned adv_writes;};
static unsigned passed,failed;
static void check(bool ok,const char*text){if(ok)passed++;else failed++,log_error("FAIL: %s",text);}

static int send(struct hci_dev*dev,const struct sk_buff*skb,void*data){
	struct endpoint*e=data;uint8_t ok=0;
	if(hci_skb_pkt_type(skb)==HCI_ACLDATA_PKT){
		int r=hci_vhci_recv(e->peer->dev,HCI_ACLDATA_PKT,skb->data,skb->len);
		const uint8_t credit[]={1,11,0,1,0};
		return r?:hci_vhci_event(dev,0x13,credit,sizeof(credit));
	}
	uint16_t op=bt_get_le16(skb->data);const uint8_t*p=skb->data+3;
	if(op==0x2008&&skb->len==3+sizeof(e->adv)){
		memcpy(e->adv,p,sizeof(e->adv));e->adv_writes++;return ENOSYS;
	}
	if(op==0x0409||op==0x040a){
		if(op==0x0409)e->accepted++;else e->refused++;
		return hci_vhci_cmd_complete(dev,op,1,&ok,1);
	}
	if(op==0x2019){
		uint8_t request[13]={5,11,0};memcpy(request+3,p+2,10);memcpy(e->key,p+12,16);
		int r=hci_vhci_cmd_complete(dev,op,1,&ok,1);
		return r?:hci_vhci_event(e->peer->dev,HCI_EV_LE_META,request,sizeof(request));
	}
	if(op==0x201a||op==0x201b){
		e->requests++;
		bool valid=op==0x201a&&bt_crypto_equal(e->peer->key,p+2,16);
		if(!valid)e->rejected++;
		uint8_t encrypted[]={valid?0:5,11,0,valid?1:0};
		int r=hci_vhci_cmd_complete(dev,op,1,&ok,1);
		if(!r)r=hci_vhci_event(dev,8,encrypted,4);
		return r?:hci_vhci_event(e->peer->dev,8,encrypted,4);
	}
	return ENOSYS;
}

static void drain(struct endpoint*e){
	for(unsigned i=0;i<24;i++)for(unsigned n=0;n<2;n++){
		struct hci_dev*d=e[n].dev;
		flush_work(&d->acl_work);flush_work(&d->rx_work);hci_mgmt_flush(d);
	}
}

static void pair_test(bool reject){
	struct endpoint e[2]={0};struct hci_conn*c[2]={0};
	static const struct hci_vhci_ops ops={.send=send};
	e[0].peer=&e[1];e[1].peer=&e[0];
	for(unsigned i=0;i<2;i++){
		e[i].dev=hci_vhci_create(&ops,&e[i]);
		if(!e[i].dev||hci_set_powered(e[i].dev,true)){check(false,"power virtual endpoints");goto done;}
		e[i].dev->bdaddr.b[0]=i+1;
	}
	check(!hci_set_connectable(e[1].dev,true)&&e[1].dev->connectable&&e[1].dev->advertising,"peripheral advertises and accepts connections");
	uint8_t request[10]={0};memcpy(request,&e[0].dev->bdaddr,6);request[9]=1;
	hci_vhci_event(e[1].dev,4,request,sizeof(request));drain(e);
	check(e[1].accepted==1&&!e[1].refused,"classic connection requests are accepted while connectable");
	check(!hci_set_connectable(e[1].dev,false),"stop accepting incoming connections");
	hci_vhci_event(e[1].dev,4,request,sizeof(request));drain(e);
	check(e[1].refused==1,"classic connection requests are rejected when disabled");
	check(!hci_set_connectable(e[1].dev,true),"restart peripheral advertising");
	for(unsigned i=0;i<2;i++){
		if(hci_conn_complete_ext(e[i].dev,11,&e[1-i].dev->bdaddr,true,0,i)){check(false,"create complementary LE roles");goto done;}
		c[i]=hci_conn_lookup_handle(e[i].dev,11);
	}
	check(!smp_pair(c[reject?1:0],true),"either role can request secure pairing");drain(e);
	check(c[0]->smp&&c[1]->smp&&c[0]->smp->phase==SMP_WAIT_USER&&c[1]->smp->phase==SMP_WAIT_USER,
		"both roles require explicit numeric confirmation");
	if(!c[0]->smp||!c[1]->smp)goto done;
	check(!smp_user_reply(c[0],true,0),"central confirms first");drain(e);
	check(bt_crypto_equal(c[0]->smp->key.key,c[1]->smp->key.key,16),"roles derive the same LTK");
	check(c[1]->smp->got_dhkey&&!c[1]->encrypted,"responder holds the DHKey check until local approval");
	check(!smp_user_reply(c[1],!reject,0),"peripheral handles the user's decision");drain(e);
	if(reject)check(!c[0]->encrypted&&!c[1]->encrypted&&c[1]->smp->phase==SMP_FAILED,"local rejection creates no encrypted bond");
	else{
		check(c[0]->encrypted&&c[1]->encrypted&&c[0]->authenticated&&c[1]->authenticated,"controller validates the peripheral LTK and encrypts both roles");
		check(e[1].requests==1&&!e[1].rejected&&c[1]->smp->phase==SMP_DONE,"LTK reply completes the peripheral bond");
	}
	check(!rfkill_set_block(&e[1].dev->radio,true)&&!e[1].dev->powered&&!e[1].dev->connectable,"rfkill closes links and advertising");
	check(hci_set_powered(e[1].dev,true)==ERFKILL,"blocked radio rejects power-on");
	check(!rfkill_set_block(&e[1].dev->radio,false)&&!hci_set_powered(e[1].dev,true),"unblocking allows the radio to start again");
done:
	for(unsigned i=0;i<2;i++){hci_conn_put(c[i]);if(e[i].dev)check(!hci_vhci_destroy(e[i].dev),"release a peripheral transport");}
}

/* The advertised name: flags first, then the name, shortened at a UTF-8 boundary. */
static void adv_name_test(void){
	struct endpoint e={0};
	static const struct hci_vhci_ops ops={.send=send};
	/* 24 ASCII bytes, then a three-byte character that straddles the 26-byte room. */
	static const char long_name[]="abcdefghijklmnopqrstuvwx\xe6\x9d\xbf-tail";
	unsigned writes;
	e.peer=&e;
	e.dev=hci_vhci_create(&ops,&e);
	if(!e.dev||hci_set_powered(e.dev,true)){
		check(false,"power an advertising endpoint");goto done;
	}
	check(!hci_set_local_name(e.dev,"piano-test")&&!hci_set_connectable(e.dev,true)&&
		e.adv[0]==15&&e.adv[1]==2&&e.adv[2]==1&&e.adv[4]==11&&e.adv[5]==9&&
		!memcmp(e.adv+6,"piano-test",10),"advertising carries the complete local name");
	writes=e.adv_writes;
	check(!hci_set_local_name(e.dev,long_name)&&e.adv_writes==writes+1&&
		e.adv[0]==3+2+24&&e.adv[4]==25&&e.adv[5]==8&&!memcmp(e.adv+6,long_name,24),
		"a renamed advertiser sends a name shortened before a split character");
done:
	if(e.dev)check(!hci_vhci_destroy(e.dev),"release an advertising transport");
}

static int peripheral_selftest(void){
	passed=failed=0;pair_test(false);pair_test(true);adv_name_test();
	log_info("Bluetooth peripheral self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(bluetooth_peripheral,"bluetooth-peripheral","LE roles and rfkill",peripheral_selftest,SELFTEST_DEFAULT);
