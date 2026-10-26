/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/smp.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/time/timer.h>

int smp_auth_method(struct smp_context*s,uint8_t local,uint8_t remote,bool initiator){
	static const uint8_t legacy[5][5]={
		{SMP_JUST_WORKS,SMP_JUST_CONFIRM,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_PASSKEY_INPUT},
		{SMP_JUST_WORKS,SMP_JUST_CONFIRM,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_PASSKEY_INPUT},
		{SMP_PASSKEY_DISPLAY,SMP_PASSKEY_DISPLAY,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_PASSKEY_DISPLAY},
		{SMP_JUST_WORKS,SMP_JUST_CONFIRM,SMP_JUST_WORKS,SMP_JUST_WORKS,SMP_JUST_CONFIRM},
		{SMP_PASSKEY_DISPLAY,SMP_PASSKEY_DISPLAY,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_OVERLAP},
	};
	static const uint8_t secure[5][5]={
		{SMP_JUST_WORKS,SMP_JUST_CONFIRM,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_PASSKEY_INPUT},
		{SMP_JUST_WORKS,SMP_NUMERIC,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_NUMERIC},
		{SMP_PASSKEY_DISPLAY,SMP_PASSKEY_DISPLAY,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_PASSKEY_DISPLAY},
		{SMP_JUST_WORKS,SMP_JUST_CONFIRM,SMP_JUST_WORKS,SMP_JUST_WORKS,SMP_JUST_CONFIRM},
		{SMP_PASSKEY_DISPLAY,SMP_NUMERIC,SMP_PASSKEY_INPUT,SMP_JUST_WORKS,SMP_NUMERIC},
	};
	if(local>4||remote>4)return EPROTO;
	s->method=s->mitm?(s->sc?secure:legacy)[remote][local]:SMP_JUST_WORKS;
	if(s->method==SMP_OVERLAP)s->method=initiator?SMP_PASSKEY_DISPLAY:SMP_PASSKEY_INPUT;
	if(initiator&&s->method==SMP_JUST_CONFIRM)s->method=SMP_JUST_WORKS;
	s->key.authenticated=s->method==SMP_PASSKEY_INPUT||s->method==SMP_PASSKEY_DISPLAY||s->method==SMP_NUMERIC;
	s->passkey_mode=s->method==SMP_PASSKEY_DISPLAY||s->method==SMP_PASSKEY_INPUT;
	if(s->mitm&&!s->key.authenticated)return EACCES;
	return s->method==SMP_PASSKEY_INPUT?ENOTSUP:0;
}

int smp_send(struct hci_conn*conn,uint8_t code,const void*data,unsigned len){
	uint8_t packet[65]={code};
	if(len>64)return EINVAL;
	memcpy(packet+1,data,len);
	return l2cap_send(conn,L2CAP_CID_SMP,packet,len+1);
}

void smp_free(struct smp_context*s){
	if(!s)return;
	bt_ecc_free(s->ecc);bt_crypto_zero(s,sizeof(*s));free(s);
}

void smp_cancel(struct hci_conn*conn,int error){
	struct smp_context*s=conn->smp;
	if(!s||s->phase==SMP_DONE||s->phase==SMP_FAILED)return;
	s->phase=SMP_FAILED;
	conn->pairing=false;
	uint8_t reason=error==EACCES?3:8;
	if(!conn->closed)smp_send(conn,5,&reason,1);
	bt_crypto_zero(s->tk,16);bt_crypto_zero(s->key.key,16);bt_crypto_zero(s->dhkey,32);bt_crypto_zero(s->mackey,16);
	bt_ecc_free(s->ecc);s->ecc=NULL;
	hci_mgmt_notify(conn,"PairComplete",error,0);
}

static void addresses(struct hci_conn*conn,uint8_t local[7],uint8_t remote[7]){
	memcpy(local,&conn->hdev->bdaddr,6);local[6]=0;
	memcpy(remote,&conn->dst,6);remote[6]=conn->dst_type;
}

static int confirm(struct hci_conn*conn){
	struct smp_context*s=conn->smp;
	uint8_t hash[16];
	int r=hwrng_read_random(s->local_rand,16,false);
	if(r)return r;
	if(s->sc)r=smp_f4(s->local_pk,s->remote_pk,s->local_rand,
		s->passkey_mode?0x80|((s->passkey>>s->round)&1):0,hash);
	else r=smp_c1(s->tk,s->local_rand,s->preq,s->pres,0,&conn->hdev->bdaddr,conn->dst_type,&conn->dst,hash);
	if(r)return r;
	s->phase=SMP_WAIT_CONFIRM;
	return smp_send(conn,3,hash,16);
}

static int dhkey_check(struct hci_conn*conn){
	struct smp_context*s=conn->smp;
	uint8_t a[7],b[7],r[16]={0},check[16];
	addresses(conn,a,b);
	int error=smp_f5(s->dhkey,s->local_rand,s->remote_rand,a,b,s->mackey,s->key.key);
	if(s->passkey_mode)bt_put_le32(r,s->passkey);
	uint8_t io[]={s->preq[1],s->preq[2],s->preq[3]};
	if(!error)error=smp_f6(s->mackey,s->local_rand,s->remote_rand,r,io,a,b,check);
	if(error)return error;
	s->phase=SMP_WAIT_DHKEY;
	return smp_send(conn,13,check,16);
}

int smp_pair(struct hci_conn*conn,bool mitm){
	if(!conn||!conn->le||conn->closed)return ENOTSUP;
	if(conn->smp&&conn->smp->phase!=SMP_DONE&&conn->smp->phase!=SMP_FAILED)return EBUSY;
	if(conn->role){uint8_t auth=mitm?0x0d:9;conn->require_mitm=mitm;return smp_send(conn,11,&auth,1);}
	smp_free(conn->smp);conn->smp=zalloc(sizeof(*conn->smp));
	struct smp_context*s=conn->smp;
	if(!s)return ENOMEM;
	s->key=(struct bt_key){.addr=conn->dst,.addr_type=conn->dst_type,.le=true,.size=16};
	s->mitm=mitm||conn->require_mitm;
	s->deadline=timer_read_milliseconds()+30000;
	const uint8_t request[]={1,1,0,s->mitm?0x0d:9,16,0,3};
	memcpy(s->preq,request,7);
	s->phase=SMP_WAIT_RSP;
	return smp_send(conn,1,request+1,6);
}

static int pairing_response(struct hci_conn*conn,const uint8_t*p){
	struct smp_context*s=conn->smp;
	if(s->phase!=SMP_WAIT_RSP||p[1]>4||p[2]||(p[3]&~0x3d)||p[4]!=16||p[5]||(p[6]&~3))return EPROTO;
	memcpy(s->pres,p,7);
	s->sc=p[3]&8;
	s->key.sc=s->sc;
	s->key.size=MIN(p[4],16);
	s->mitm|=(s->preq[3]|s->pres[3])&4;
	int method=smp_auth_method(s,s->preq[1],p[1],true);
	if(method)return method;
	if(s->passkey_mode){
		uint32_t random;
		int r=hwrng_read_random(&random,sizeof(random),false);
		if(r)return r;
		s->passkey=random%1000000;
		bt_put_le32(s->tk,s->passkey);
		hci_mgmt_notify(conn,"PasskeyNotify",0,s->passkey);
	}
	if(s->sc){
		s->ecc=bt_ecc_create(s->local_pk);
		if(!s->ecc)return errno;
		s->phase=SMP_WAIT_PUBLIC;
		return smp_send(conn,12,s->local_pk,64);
	}
	if(!s->passkey_mode){
		s->phase=SMP_WAIT_USER;
		hci_mgmt_notify(conn,"UserConfirmRequest",0,0);
		return 0;
	}
	return confirm(conn);
}

int smp_user_reply(struct hci_conn*conn,bool accept,uint32_t passkey){
	struct smp_context*s=conn?conn->smp:NULL;
	(void)passkey;
	if(!s||s->phase!=SMP_WAIT_USER)return EINVAL;
	if(conn->role)return smp_peripheral_reply(conn,accept);
	if(!accept){smp_cancel(conn,EACCES);return 0;}
	s->confirmed=true;
	return s->sc?dhkey_check(conn):confirm(conn);
}

static int random_received(struct hci_conn*conn,const uint8_t*random){
	struct smp_context*s=conn->smp;
	uint8_t check[16];
	if(s->phase!=SMP_WAIT_RANDOM)return EPROTO;
	memcpy(s->remote_rand,random,16);
	int r;
	if(s->sc)r=smp_f4(s->remote_pk,s->local_pk,random,s->passkey_mode?0x80|((s->passkey>>s->round)&1):0,check);
	else r=smp_c1(s->tk,random,s->preq,s->pres,0,&conn->hdev->bdaddr,conn->dst_type,&conn->dst,check);
	if(r||!bt_crypto_equal(check,s->remote_confirm,16))return EACCES;
	if(!s->sc){
		if((r=smp_s1(s->tk,s->remote_rand,s->local_rand,s->key.key)))return r;
		memset(s->key.key+s->key.size,0,16-s->key.size);
		s->phase=SMP_WAIT_ENCRYPT;
		return hci_le_start_encrypt(conn,&s->key);
	}
	if(s->passkey_mode){
		if(++s->round<20)return confirm(conn);
		return dhkey_check(conn);
	}
	unsigned value=0;
	if(s->key.authenticated&&(r=smp_g2(s->local_pk,s->remote_pk,s->local_rand,s->remote_rand,&value)))return r;
	s->phase=SMP_WAIT_USER;
	hci_mgmt_notify(conn,"UserConfirmRequest",0,value);
	return 0;
}

static void pairing_done(struct hci_conn*conn){
	struct smp_context*s=conn->smp;
	if((s->mitm||conn->require_mitm)&&!s->key.authenticated){smp_cancel(conn,EACCES);return;}
	if(!s->encrypted||(!s->sc&&(s->pres[6]&1)&&!s->got_master)||((s->pres[6]&2)&&!s->got_ident))return;
	s->phase=SMP_DONE;
	conn->authenticated=s->key.authenticated;
	if((s->preq[3]&s->pres[3]&1)&&(s->sc||s->got_master))hci_mgmt_new_key(conn,&s->key);
	conn->pairing=false;
	bt_crypto_zero(s->tk,16);bt_crypto_zero(s->dhkey,32);bt_crypto_zero(s->mackey,16);
	bt_ecc_free(s->ecc);s->ecc=NULL;
	hci_mgmt_notify(conn,"PairComplete",0,0);
}

void smp_encrypt_change(struct hci_conn*conn,bool enabled,int error){
	struct smp_context*s=conn->smp;
	if(!s||s->phase!=SMP_WAIT_ENCRYPT)return;
	if((s->mitm||conn->require_mitm)&&!s->key.authenticated){conn->encrypted=false;smp_cancel(conn,EACCES);return;}
	if(error||!enabled){smp_cancel(conn,error?:EACCES);return;}
	s->encrypted=true;s->phase=SMP_WAIT_KEYS;
	if(conn->role){int r=smp_peripheral_encrypted(conn);if(r)smp_cancel(conn,r);return;}
	if(s->sc){memset(s->key.rand,0,8);s->key.ediv=0;}
	pairing_done(conn);
}

void smp_recv(struct hci_conn*conn,struct sk_buff*skb){
	struct smp_context*s=conn->smp;
	const uint8_t*p=skb->data;
	unsigned len=skb->len;
	int r=EPROTO;
	if(!len)goto done;
	if(conn->role){r=smp_peripheral_recv(conn,p,len);goto done;}
	if(!s||s->phase==SMP_DONE||s->phase==SMP_FAILED){
		uint8_t reason=5;
		if(p[0]!=5)smp_send(conn,5,&reason,1);
		goto done;
	}
	switch(p[0]){
		case 2:if(len==7)r=pairing_response(conn,p);break;
		case 3:
			if(len!=17||s->phase!=SMP_WAIT_CONFIRM)break;
			memcpy(s->remote_confirm,p+1,16);s->phase=SMP_WAIT_RANDOM;
			r=smp_send(conn,4,s->local_rand,16);break;
		case 4:if(len==17)r=random_received(conn,p+1);break;
		case 5:r=EACCES;break;
		case 6:
			if(len!=17||s->sc||s->phase!=SMP_WAIT_KEYS||!(s->pres[6]&1))break;
			memcpy(s->key.key,p+1,16);memset(s->key.key+s->key.size,0,16-s->key.size);
			s->got_key=true;r=0;break;
		case 7:
			if(len!=11||!s->got_key||s->phase!=SMP_WAIT_KEYS)break;
			s->key.ediv=bt_get_le16(p+1);memcpy(s->key.rand,p+3,8);
			s->got_master=true;r=0;break;
		case 8:
			if(len!=17||s->phase!=SMP_WAIT_KEYS||!(s->pres[6]&2))break;
			memcpy(s->key.irk,p+1,16);s->key.has_irk=true;r=0;break;
		case 9:
			if(len!=8||s->phase!=SMP_WAIT_KEYS||!s->key.has_irk||p[1]>1)break;
			s->key.addr_type=p[1];memcpy(&s->key.addr,p+2,6);s->got_ident=true;r=0;break;
		case 12:
			if(len!=65||s->phase!=SMP_WAIT_PUBLIC||bt_crypto_equal(s->local_pk,p+1,64))break;
			memcpy(s->remote_pk,p+1,64);
			if((r=bt_ecc_dhkey(s->ecc,s->remote_pk,s->dhkey)))break;
			if(s->passkey_mode)r=confirm(conn);
			else{
				r=hwrng_read_random(s->local_rand,16,false);
				s->phase=SMP_WAIT_CONFIRM;
			}
			break;
		case 13:
			{
				if(len!=17||s->phase!=SMP_WAIT_DHKEY)break;
				uint8_t a[7],b[7],random[16]={0},check[16],io[]={s->pres[1],s->pres[2],s->pres[3]};
				addresses(conn,a,b);
				if(s->passkey_mode)bt_put_le32(random,s->passkey);
				r=smp_f6(s->mackey,s->remote_rand,s->local_rand,random,io,b,a,check);
				if(!r&&!bt_crypto_equal(check,p+1,16))r=EACCES;
				if(!r){s->phase=SMP_WAIT_ENCRYPT;r=hci_le_start_encrypt(conn,&s->key);}
				break;
			}
		default:break;
	}
	if(!r&&s->phase==SMP_WAIT_KEYS)pairing_done(conn);
done:
	if(r)smp_cancel(conn,r);
	kfree_skb(skb);
}
