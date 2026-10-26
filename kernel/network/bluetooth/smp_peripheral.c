/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/smp.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/time/timer.h>

static void addresses(struct hci_conn*c,uint8_t a[7],uint8_t b[7]){
	memcpy(a,&c->dst,6);a[6]=c->dst_type;
	memcpy(b,&c->hdev->bdaddr,6);b[6]=0;
}

static int confirm(struct hci_conn*c){
	struct smp_context*s=c->smp;uint8_t hash[16];
	int r=hwrng_read_random(s->local_rand,16,false);
	if(r)return r;
	if(s->sc)r=smp_f4(s->local_pk,s->remote_pk,s->local_rand,s->passkey_mode?0x80|((s->passkey>>s->round)&1):0,hash);
	else r=smp_c1(s->tk,s->local_rand,s->preq,s->pres,c->dst_type,&c->dst,0,&c->hdev->bdaddr,hash);
	if(r)return r;
	s->phase=SMP_WAIT_RANDOM;
	return smp_send(c,3,hash,16);
}

static void done(struct hci_conn*c){
	struct smp_context*s=c->smp;
	if((s->mitm||c->require_mitm)&&!s->key.authenticated){smp_cancel(c,EACCES);return;}
	if(!s->encrypted||((s->pres[5]&2)&&!s->got_ident))return;
	s->phase=SMP_DONE;c->authenticated=s->key.authenticated;c->pairing=false;
	if((s->preq[3]&s->pres[3]&1)&&(s->sc||(s->pres[6]&1)))hci_mgmt_new_key(c,&s->key);
	bt_crypto_zero(s->tk,16);bt_crypto_zero(s->dhkey,32);bt_crypto_zero(s->mackey,16);
	bt_ecc_free(s->ecc);s->ecc=NULL;
	hci_mgmt_notify(c,"PairComplete",0,0);
}

static int check_dhkey(struct hci_conn*c){
	struct smp_context*s=c->smp;
	uint8_t a[7],b[7],r[16]={0},hash[16],io[]={s->preq[1],s->preq[2],s->preq[3]};
	addresses(c,a,b);if(s->passkey_mode)bt_put_le32(r,s->passkey);
	int error=smp_f6(s->mackey,s->remote_rand,s->local_rand,r,io,a,b,hash);
	if(error||!bt_crypto_equal(hash,s->peer_check,16))return error?:EACCES;
	if(!s->confirmed)return 0;
	io[0]=s->pres[1];io[1]=s->pres[2];io[2]=s->pres[3];
	error=smp_f6(s->mackey,s->local_rand,s->remote_rand,r,io,b,a,hash);
	if(error)return error;
	s->phase=SMP_WAIT_ENCRYPT;
	return smp_send(c,13,hash,16);
}

int smp_peripheral_reply(struct hci_conn*c,bool accept){
	struct smp_context*s=c->smp;
	if(!accept){smp_cancel(c,EACCES);return 0;}
	s->confirmed=true;
	if(s->sc){s->phase=SMP_WAIT_DHKEY;return s->got_dhkey?check_dhkey(c):0;}
	s->phase=SMP_WAIT_CONFIRM;
	return s->got_confirm?confirm(c):0;
}

static int pairing_request(struct hci_conn*c,const uint8_t*p){
	if(c->smp&&c->smp->phase!=SMP_DONE&&c->smp->phase!=SMP_FAILED)return EBUSY;
	if(p[1]>4||p[2]||p[4]!=16||(p[5]&~7)||(p[6]&~7)||(p[3]&~0x3d))return EPROTO;
	smp_free(c->smp);c->smp=zalloc(sizeof(*c->smp));
	struct smp_context*s=c->smp;
	if(!s)return ENOMEM;
	s->key=(struct bt_key){.addr=c->dst,.addr_type=c->dst_type,.le=true,.size=16};
	s->sc=p[3]&8;s->mitm=c->require_mitm||(p[3]&4);s->key.sc=s->sc;
	int method=smp_auth_method(s,1,p[1],false);
	if(method)return method;
	s->deadline=timer_read_milliseconds()+30000;c->pairing=true;
	memcpy(s->preq,p,7);
	uint8_t response[]={2,1,0,(p[3]&9)|(s->mitm?4:0),16,p[5]&2,s->sc?0:p[6]&1};
	memcpy(s->pres,response,7);
	int r=smp_send(c,2,response+1,6);
	if(r)return r;
	if(s->passkey_mode){
		uint32_t value;
		if((r=hwrng_read_random(&value,sizeof(value),false)))return r;
		s->passkey=value%1000000;bt_put_le32(s->tk,s->passkey);s->confirmed=true;
		hci_mgmt_notify(c,"PasskeyNotify",0,s->passkey);
	}
	if(s->sc){
		s->ecc=bt_ecc_create(s->local_pk);
		if(!s->ecc)return errno;
		s->phase=SMP_WAIT_PUBLIC;
	}else if(s->passkey_mode)s->phase=SMP_WAIT_CONFIRM;
	else{s->phase=SMP_WAIT_USER;hci_mgmt_notify(c,"UserConfirmRequest",0,0);}
	return 0;
}

static int random_received(struct hci_conn*c,const uint8_t*random){
	struct smp_context*s=c->smp;uint8_t hash[16];int r=0;
	if(s->phase!=SMP_WAIT_RANDOM)return EPROTO;
	memcpy(s->remote_rand,random,16);
	if(!s->sc)r=smp_c1(s->tk,random,s->preq,s->pres,c->dst_type,&c->dst,0,&c->hdev->bdaddr,hash);
	else if(s->passkey_mode)r=smp_f4(s->remote_pk,s->local_pk,random,0x80|((s->passkey>>s->round)&1),hash);
	if(r||((!s->sc||s->passkey_mode)&&!bt_crypto_equal(hash,s->remote_confirm,16)))return r?:EACCES;
	if((r=smp_send(c,4,s->local_rand,16)))return r;
	if(!s->sc){
		r=smp_s1(s->tk,s->local_rand,s->remote_rand,s->key.key);
		s->phase=SMP_WAIT_ENCRYPT;return r;
	}
	if(s->passkey_mode&&++s->round<20){s->phase=SMP_WAIT_CONFIRM;return 0;}
	uint8_t a[7],b[7];addresses(c,a,b);
	if((r=smp_f5(s->dhkey,s->remote_rand,s->local_rand,a,b,s->mackey,s->key.key)))return r;
	if(s->passkey_mode){s->phase=SMP_WAIT_DHKEY;return 0;}
	unsigned value=0;
	if(s->key.authenticated&&(r=smp_g2(s->remote_pk,s->local_pk,s->remote_rand,s->local_rand,&value)))return r;
	s->phase=SMP_WAIT_USER;hci_mgmt_notify(c,"UserConfirmRequest",0,value);return 0;
}

int smp_peripheral_encrypted(struct hci_conn*c){
	struct smp_context*s=c->smp;
	if(!s->sc&&(s->pres[6]&1)){
		uint8_t master[10];
		int r=hwrng_read_random(s->key.key,16,false);
		if(!r)r=hwrng_read_random(master,sizeof(master),false);
		if(r)return r;
		s->key.ediv=bt_get_le16(master);memcpy(s->key.rand,master+2,8);
		if((r=smp_send(c,6,s->key.key,16))||(r=smp_send(c,7,master,sizeof(master))))return r;
	}
	done(c);return 0;
}

int smp_peripheral_recv(struct hci_conn*c,const uint8_t*p,unsigned len){
	if(p[0]==1&&len==7){
		int r=pairing_request(c,p);
		if(r&&(!c->smp||c->smp->phase==SMP_DONE||c->smp->phase==SMP_FAILED)){
			uint8_t reason=8;smp_send(c,5,&reason,1);
		}
		return r;
	}
	struct smp_context*s=c->smp;
	if(!s||s->phase==SMP_DONE||s->phase==SMP_FAILED){
		uint8_t reason=5;
		if(p[0]!=5)smp_send(c,5,&reason,1);
		return 0;
	}
	switch(p[0]){
		case 3:
			if(len!=17||(s->phase!=SMP_WAIT_CONFIRM&&s->phase!=SMP_WAIT_USER)||s->got_confirm)return EPROTO;
			memcpy(s->remote_confirm,p+1,16);s->got_confirm=true;
			if(s->phase==SMP_WAIT_USER)return 0;
			s->got_confirm=false;return confirm(c);
		case 4:if(len==17)return random_received(c,p+1);break;
		case 5:return EACCES;
		case 8:
			if(len!=17||s->phase!=SMP_WAIT_KEYS||!(s->pres[5]&2))break;
			memcpy(s->key.irk,p+1,16);s->key.has_irk=true;return 0;
		case 9:
			if(len!=8||s->phase!=SMP_WAIT_KEYS||!s->key.has_irk||p[1]>1)break;
			s->key.addr_type=p[1];memcpy(&s->key.addr,p+2,6);s->got_ident=true;done(c);return 0;
		case 12:
			if(len!=65||s->phase!=SMP_WAIT_PUBLIC||bt_crypto_equal(s->local_pk,p+1,64))break;
			memcpy(s->remote_pk,p+1,64);
			int r=bt_ecc_dhkey(s->ecc,s->remote_pk,s->dhkey);
			if(r)return r;
			if((r=smp_send(c,12,s->local_pk,64)))return r;
			s->phase=SMP_WAIT_CONFIRM;return s->passkey_mode?0:confirm(c);
		case 13:
			if(len!=17||!s->sc||(s->phase!=SMP_WAIT_USER&&s->phase!=SMP_WAIT_DHKEY)||s->got_dhkey)break;
			memcpy(s->peer_check,p+1,16);s->got_dhkey=true;return check_dhkey(c);
		default:break;
	}
	return EPROTO;
}
