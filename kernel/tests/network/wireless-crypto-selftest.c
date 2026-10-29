/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "wireless-crypto-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/crypt/ecdh.h>
#include<kernel/crypt/hash.h>
#include"../../network/mac80211/ieee80211_i.h"

extern int crypto_software_aes_submit(crypto_request*request);

struct offload_fixture{
	unsigned installs,removes,length;
	unsigned authorizations;
	int error,authorize_error;
	bool authorized;
	uint8_t frame[64];
};

static int offload_key(struct ieee80211_hw*hw,enum set_key_cmd cmd,
	struct ieee80211_vif*vif,struct ieee80211_key_conf*key){
	struct offload_fixture*f=hw->priv;
	(void)vif;(void)key;
	if(cmd==SET_KEY)f->installs++;else f->removes++;
	return f->error;
}

static int offload_authorize(struct ieee80211_hw*hw,struct ieee80211_vif*vif,bool authorized){
	struct offload_fixture*f=hw->priv;
	(void)vif;
	f->authorizations++;
	if(!f->authorize_error)f->authorized=authorized;
	return f->authorize_error;
}

static int offload_tx(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb){
	struct offload_fixture*f=hw->priv;
	(void)vif;
	f->length=skb->len;
	memcpy(f->frame,skb->data,MIN(skb->len,sizeof(f->frame)));
	kfree_skb(skb);
	return 0;
}

static int wireless_offload_test(void){
	const struct ieee80211_ops ops={.tx=offload_tx,.set_key=offload_key,.set_station_authorized=offload_authorize};
	struct ieee80211_local*l=zalloc(sizeof(*l));
	struct offload_fixture f={0};
	struct wiphy*p=zalloc(sizeof(*p));
	uint8_t data[18]={2,0,0,0,0,1,2,0,0,0,0,2,0x88,0x8e,1,2,3,4};
	uint8_t key[16]={1},seq[6]={9};
	struct key_params params={.cipher=WLAN_CIPHER_SUITE_CCMP,.key=key,.key_len=16,
		.seq=seq,.seq_len=6};
	struct ieee80211_rx_status status={.flag=IEEE80211_RX_PN_VALID,.pn=10,.tid=16};
	struct sk_buff*mgmt=NULL,*replay=NULL;
	int r=EIO;
	if(!l||!p){free(l);free(p);return ENOMEM;}
	p->priv=l;
	l->ops=&ops;l->hw.wiphy=p;l->hw.priv=&f;l->wdev.wiphy=p;
	l->wdev.state=CFG80211_ASSOCIATED;l->wdev.privacy=true;l->started=true;
	memcpy(l->vif.addr,data+6,6);memcpy(l->vif.bssid,data,6);
	#define check(_expr) do{if(!(_expr)){log_error("offload line %u: %s",__LINE__,#_expr);goto out;}}while(0)
	check(!ieee80211_tx_ethernet(l,data,sizeof(data),true,true)&&f.length==36);
	check(!(f.frame[1]&0x40)&&f.frame[30]==0x88&&f.frame[31]==0x8e);
	check(mac80211_config_ops.set_station(p,&l->wdev,true)==ENOKEY&&!f.authorizations);
	check(!mac80211_config_ops.add_key(p,&l->wdev,0,true,&params));
	check(f.installs==1&&l->keys[0].offloaded&&!l->hw.tx_encap_offload);
	f.authorize_error=EIO;
	check(mac80211_config_ops.set_station(p,&l->wdev,true)==EIO&&!f.authorized);
	f.authorize_error=0;
	check(!mac80211_config_ops.set_station(p,&l->wdev,true)&&f.authorizations==2&&f.authorized);
	check(!ieee80211_tx_ethernet(l,data,sizeof(data),true,true)&&f.length==36);
	check(!(f.frame[1]&0x40)&&f.frame[30]==0x88&&!l->keys[0].tx_pn);
	check(!ieee80211_tx_ethernet(l,data,sizeof(data),true,false)&&f.length==36);
	check((f.frame[1]&0x40)&&f.frame[24]==0xaa&&f.frame[30]==0x88&&!l->keys[0].tx_pn);
	l->wdev.authorized=true;data[13]=0xb5;
	check(!ieee80211_tx_ethernet(l,data,sizeof(data),false,false)&&f.length==36&&(f.frame[1]&0x40));
	check(ieee80211_tx_ethernet(l,data,sizeof(data),false,true)==EINVAL);
	check(ieee80211_rx_replay(&l->keys[0],&status));
	check(!ieee80211_rx_replay(&l->keys[0],&status));
	status.tid=0;check(ieee80211_rx_replay(&l->keys[0],&status));
	status.pn=9;check(!ieee80211_rx_replay(&l->keys[0],&status));
	status.pn=11;status.flag=0;check(!ieee80211_rx_replay(&l->keys[0],&status));
	status.flag=IEEE80211_RX_PN_VALID;status.tid=17;
	check(!ieee80211_rx_replay(&l->keys[0],&status));
	status.tid=0;status.pn=1ULL<<48;check(!ieee80211_rx_replay(&l->keys[0],&status));
	check(!mac80211_config_ops.add_key(p,&l->wdev,0,true,&params)&&f.installs==1);
	check(l->keys[0].hw_rx_pn[0]==10&&l->keys[0].hw_rx_pn[16]==10);
	mgmt=ieee80211_mgmt_frame(l,IEEE80211_STYPE_DEAUTH,l->vif.bssid,l->vif.bssid,2);
	check(mgmt);
	ieee80211_put_le16(mgmt->data+24,3);
	check(!ieee80211_ccmp_encrypt(&l->keys[0],mgmt)&&mgmt->len==42);
	check((mgmt->data[1]&0x40)&&mgmt->data[24]==1&&mgmt->data[32]==3&&!mgmt->data[33]);
	check(!memcmp(mgmt->data+34,(uint8_t[8]){0},8));
	IEEE80211_SKB_RXCB(mgmt)->flag=IEEE80211_RX_DECRYPTED;
	replay=skb_copy(mgmt,GFP_KERNEL);check(replay);
	struct ieee80211_key peer=l->keys[0];peer.rx_pn=0;
	check(!ieee80211_ccmp_decrypt(&peer,mgmt)&&mgmt->len==26&&mgmt->data[24]==3);
	check(ieee80211_ccmp_decrypt(&peer,replay)==EALREADY);
	check(!mac80211_config_ops.del_key(p,&l->wdev,0,true)&&f.removes==1&&!l->keys[0].valid);
	check(!f.authorized&&f.authorizations==3);
	check(ieee80211_tx_ethernet(l,data,sizeof(data),false,false)==EACCES);
	f.error=EIO;
	check(mac80211_config_ops.add_key(p,&l->wdev,0,true,&params)==EIO&&!l->keys[0].valid);
	f.error=EOPNOTSUPP;
	check(!mac80211_config_ops.add_key(p,&l->wdev,0,true,&params)&&!l->keys[0].offloaded);
	l->wdev.authorized=true;
	data[13]=0x8e;
	check(!ieee80211_tx_ethernet(l,data,sizeof(data),true,true)&&f.length==36&&!l->keys[0].tx_pn);
	check(!(f.frame[1]&0x40)&&f.frame[30]==0x88);
	data[13]=0xb5;
	check(!ieee80211_tx_ethernet(l,data,sizeof(data),false,false)&&f.length==52&&l->keys[0].tx_pn==1);
	r=0;
out:
	kfree_skb(mgmt);kfree_skb(replay);
	crypto_memzero(l,sizeof(*l));free(l);free(p);
	#undef check
	return r;
}

static int wireless_aes_provider_vector(void){
	static const uint8_t key[]={0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
		0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
	static const uint8_t input[]={0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,
		0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
	static const uint8_t expected[]={0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,
		0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
	uint8_t accelerated[16],software[16];
	crypto_request req={.algorithm=CRYPTO_ALGORITHM_AES_ECB,.encrypt=true,.key=key,
		.key_length=sizeof(key),.src=input,.dst=accelerated,.length=sizeof(input)};
	int accelerated_result=crypto_submit(&req);
	if(accelerated_result||memcmp(accelerated,expected,sizeof(expected))){
		log_error("AES CE encrypt failed");
		return ENOKEY;
	}
	req.encrypt=false;req.src=accelerated;req.dst=software;
	int decrypt_result=crypto_submit(&req);
	if(decrypt_result||memcmp(software,input,sizeof(input))){
		log_error("AES CE decrypt failed");
		return EBADMSG;
	}
	req.dst=software;
	int software_result=crypto_software_aes_submit(&req);
	if(software_result||memcmp(input,software,sizeof(software))){
		log_error("AES software decrypt failed");
		return EACCES;
	}
	return 0;
}

static int wireless_kdf_vector(void){
	static const uint8_t hmac_expected[]={0xde,0x7c,0x9b,0x85,0xb8,0xb7,0x8a,0xa6,0xbc,0x8a,0x7a,0x36,0xf7,0x0a,0x90,0x70,0x1c,0x9d,0xb4,0xd9};
	static const uint8_t pbkdf_expected[]={0x4b,0x00,0x79,0x01,0xb7,0x65,0x48,0x9a,0xbe,0xad,0x49,0xd9,0x26,0xf7,0x21,0xd0,0x65,0xa4,0x29,0xc1};
	static const uint8_t cmac_key[]={0x2b,0x7e,0x15,0x16,0x28,0xae,0xd2,0xa6,0xab,0xf7,0x15,0x88,0x09,0xcf,0x4f,0x3c};
	static const uint8_t cmac_msg[]={0x6b,0xc1,0xbe,0xe2,0x2e,0x40,0x9f,0x96,0xe9,0x3d,0x7e,0x11,0x73,0x93,0x17,0x2a};
	static const uint8_t cmac_expected[]={0x07,0x0a,0x16,0xb4,0x6b,0x4d,0x41,0x44,0xf7,0x9b,0xdd,0x9d,0xd0,0x4a,0x28,0x7c};
	static const uint8_t kw_key[]={0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
	static const uint8_t kw_plain[]={0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
	static const uint8_t kw_expected[]={0x1f,0xa6,0x8b,0x0a,0x81,0x12,0xb4,0x47,0xae,0xf3,0x4b,0xd8,0xfb,0x5a,0x7b,0x82,0x9d,0x3e,0x86,0x23,0x71,0xd2,0xcf,0xe5};
	uint8_t digest[64],derived[20],cmac[16],wrapped[24],plain[16];
	crypto_request req={.algorithm=CRYPTO_ALGORITHM_HMAC_SHA1,.auth_key=(const uint8_t*)"key",.auth_key_length=3,
		.src="The quick brown fox jumps over the lazy dog",.length=43,.digest=digest,.digest_length=sizeof(digest)};
	if(crypto_submit(&req)||memcmp(digest,hmac_expected,20))return EIO;
	if(crypto_pbkdf2(CRYPTO_ALGORITHM_HMAC_SHA1,"password",8,"salt",4,4096,derived,sizeof(derived))||memcmp(derived,pbkdf_expected,sizeof(derived)))return EIO;
	memzero(digest,sizeof(digest));
	req=(crypto_request){.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=cmac_key,.key_length=16,.src=cmac_msg,.length=16,.digest=cmac,.digest_length=sizeof(cmac)};
	if(crypto_submit(&req)||memcmp(cmac,cmac_expected,sizeof(cmac)))return EIO;
	req=(crypto_request){.algorithm=CRYPTO_ALGORITHM_AES_KW,.encrypt=true,.key=kw_key,.key_length=16,.src=kw_plain,.dst=wrapped,.length=16,.output_length=24};
	if(crypto_submit(&req)||memcmp(wrapped,kw_expected,sizeof(wrapped))){log_error("kw wrap failed");return EIO;}
	req.encrypt=false;req.src=wrapped;req.dst=plain;req.length=24;req.output_length=16;
	if(crypto_submit(&req)||memcmp(plain,kw_plain,sizeof(plain)))return EIO;
	crypto_memzero(digest,sizeof(digest));crypto_memzero(derived,sizeof(derived));crypto_memzero(cmac,sizeof(cmac));
	crypto_memzero(wrapped,sizeof(wrapped));crypto_memzero(plain,sizeof(plain));
	return 0;
}

static int wireless_ccm_vector(void){
	/* NIST SP800-38C, appendix C, example 1. */
	static const uint8_t expected[]={0x71,0x62,0x01,0x5b,0x4d,0xac,0x25,0x5d};
	uint8_t key[16],aad[8],iv[16]={7},data[8]={0x20,0x21,0x22,0x23};
	for(unsigned i=0;i<16;i++)key[i]=0x40+i;
	for(unsigned i=0;i<8;i++)aad[i]=i;
	for(unsigned i=0;i<7;i++)iv[i+1]=0x10+i;
	crypto_request req={
		.algorithm=CRYPTO_ALGORITHM_AES_CCM,.encrypt=true,.key=key,.key_length=16,
		.iv=iv,.iv_length=16,.src=data,.dst=data,.length=4,
		.associated_data=aad,.associated_data_length=8,.tag=data+4,.tag_length=4,
	};
	int r=crypto_submit(&req);
	if(r||memcmp(data,expected,8))return EIO;
	req.encrypt=false;
	if(crypto_submit(&req)||memcmp(data,"\x20\x21\x22\x23",4))return EIO;
	memcpy(data,expected,8);
	data[7]^=1;
	if(crypto_submit(&req)!=EBADMSG||memcmp(data,"\0\0\0\0",4))return EIO;
	return 0;
}

static int wireless_crypto_selftest(void){
	struct ieee80211_key tx={.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_CCMP,.keylen=16,.pairwise=true}};
	struct ieee80211_key rx=tx;
	struct sk_buff*skb=NULL,*replay=NULL,*bad=NULL;
	int r=wireless_offload_test();
	if(r)return r;
	r=wireless_aes_provider_vector();
	if(r==ENOKEY)log_error("AES provider encrypt vector failed");
	else if(r==EBADMSG)log_error("AES provider decrypt vector failed");
	else if(r==EACCES)log_error("AES software vector failed");
	if(r)return r;
	r=wireless_kdf_vector();
	if(r){log_error("KDF vector failed");return r;}
	r=wireless_ccm_vector();
	if(r){log_error("CCM vector failed");return r;}
	{
		uint8_t a[32]={1},b[32]={2},ap[97],bp[97],az[48],bz[48];
		size_t apl,bpl,azl,bzl;
		int er=crypto_ecdh_public(CRYPTO_ECDH_P256,a,sizeof(a),ap,sizeof(ap),&apl);
		if(er){log_error("ECDH public A failed: %d",er);return EIO;}
		er=crypto_ecdh_public(CRYPTO_ECDH_P256,b,sizeof(b),bp,sizeof(bp),&bpl);
		if(er){log_error("ECDH public B failed: %d",er);return EIO;}
		er=crypto_ecdh_compute(CRYPTO_ECDH_P256,a,sizeof(a),bp,bpl,az,sizeof(az),&azl);
		if(er){log_error("ECDH secret A failed: %d",er);return EIO;}
		er=crypto_ecdh_compute(CRYPTO_ECDH_P256,b,sizeof(b),ap,apl,bz,sizeof(bz),&bzl);
		if(er){log_error("ECDH secret B failed: %d",er);return EIO;}
		if(azl!=bzl||memcmp(az,bz,azl)){log_error("ECDH secret mismatch");return EIO;}
		crypto_memzero(ap,sizeof(ap));crypto_memzero(bp,sizeof(bp));
		crypto_memzero(az,sizeof(az));crypto_memzero(bz,sizeof(bz));
	}
	uint8_t plain[36]={8,2,0,0,2,0,0,0,0,2,2,0,0,0,0,1,2,0,0,0,0,1,0x10,0,
		0xaa,0xaa,3,0,0,0,0x88,0xb5,'w','i','f','i'};
	if(!(skb=alloc_skb(sizeof(plain)+16,GFP_KERNEL)))return ENOMEM;
	skb_put_data(skb,plain,sizeof(plain));
	r=EIO;
	if(ieee80211_ccmp_encrypt(&tx,skb)||tx.tx_pn!=1||skb->len!=sizeof(plain)+16)goto out;
	if(skb->data[24]!=1||skb->data[27]!=0x20||!(skb->data[1]&0x40))goto out;
	if(!(replay=skb_copy(skb,GFP_KERNEL))||!(bad=skb_copy(skb,GFP_KERNEL))){r=ENOMEM;goto out;}
	bad->data[bad->len-1]^=1;
	if(ieee80211_ccmp_decrypt(&rx,bad)!=EBADMSG||rx.rx_pn)goto out;
	if(ieee80211_ccmp_decrypt(&rx,skb)||rx.rx_pn!=1||skb->len!=sizeof(plain))goto out;
	plain[1]|=0x40;
	if(memcmp(skb->data,plain,sizeof(plain)))goto out;
	if(ieee80211_ccmp_decrypt(&rx,replay)!=EALREADY||rx.rx_pn!=1)goto out;
	tx.tx_pn=UINT64_C(0xffffffffffff);
	if(ieee80211_ccmp_encrypt(&tx,skb)!=EOVERFLOW)goto out;
	r=0;
out:
	kfree_skb(skb);kfree_skb(replay);kfree_skb(bad);
	crypto_memzero(&tx,sizeof(tx));crypto_memzero(&rx,sizeof(rx));
	return r;
}

REGISTER_DRIVER_SELFTEST(wireless_crypto,"wireless-crypto","CCM vectors and CCMP replay self test",wireless_crypto_selftest,SELFTEST_DEFAULT);
