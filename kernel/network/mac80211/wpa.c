/* SPDX-License-Identifier: GPL-2.0-only */
#include"ieee80211_i.h"
#include<stdlib.h>

static int ccmp_crypt(struct ieee80211_key*key,struct sk_buff*skb,uint64_t pn,bool encrypt){
	uint8_t aad[22],iv[16]={1};
	uint16_t fc=ieee80211_get_le16(skb->data);
	bool management=(fc&0x000c)==IEEE80211_FTYPE_MGMT;
	ieee80211_put_le16(aad,(fc&~(management?0x3800U:0x3870U))|IEEE80211_FCTL_PROTECTED);
	if(management)iv[1]=0x10;
	memcpy(aad+2,skb->data+4,18);
	aad[20]=skb->data[22]&15;aad[21]=0;
	memcpy(iv+2,skb->data+10,6);
	for(unsigned i=0;i<6;i++)iv[13-i]=pn>>(8*i);
	crypto_request req={
		.algorithm=CRYPTO_ALGORITHM_AES_CCM,.encrypt=encrypt,
		.key=key->conf.key,.key_length=16,.iv=iv,.iv_length=sizeof(iv),
		.src=skb->data+32,.dst=skb->data+32,.length=skb->len-40,
		.associated_data=aad,.associated_data_length=sizeof(aad),
		.tag=skb->data+skb->len-8,.tag_length=8,
	};
	return crypto_submit(&req);
}

int ieee80211_ccmp_encrypt(struct ieee80211_key*key,struct sk_buff*skb){
	if(!key->valid||key->conf.cipher!=WLAN_CIPHER_SUITE_CCMP)return ENOKEY;
	if(skb->len<24||skb_tailroom(skb)<16||skb_cloned(skb))return EINVAL;
	uint16_t fc=ieee80211_get_le16(skb->data);
	if((fc&0x00fc)!=IEEE80211_FTYPE_DATA&&(fc&0x000c)!=IEEE80211_FTYPE_MGMT)return EOPNOTSUPP;
	if(key->tx_pn==UINT64_C(0xffffffffffff))return EOVERFLOW;
	uint64_t pn=++key->tx_pn;
	size_t len=skb->len-24;
	skb_put_zero(skb,16);
	memmove(skb->data+32,skb->data+24,len);
	uint8_t*ccmp=skb->data+24;
	ccmp[0]=pn;ccmp[1]=pn>>8;ccmp[2]=0;ccmp[3]=0x20|(key->conf.keyidx<<6);
	for(unsigned i=0;i<4;i++)ccmp[4+i]=pn>>(16+8*i);
	ieee80211_put_le16(skb->data,fc|IEEE80211_FCTL_PROTECTED);
	if(key->offloaded&&(fc&0x000c)==IEEE80211_FTYPE_MGMT)return 0;
	return ccmp_crypt(key,skb,pn,true);
}

int ieee80211_ccmp_decrypt(struct ieee80211_key*key,struct sk_buff*skb){
	if(!key->valid||key->conf.cipher!=WLAN_CIPHER_SUITE_CCMP)return ENOKEY;
	if(skb->len<40||skb_cloned(skb))return EINVAL;
	uint16_t fc=ieee80211_get_le16(skb->data);
	if(((fc&0x00fc)!=IEEE80211_FTYPE_DATA&&(fc&0x000c)!=IEEE80211_FTYPE_MGMT)||!(fc&IEEE80211_FCTL_PROTECTED))return EINVAL;
	const uint8_t*ccmp=skb->data+24;
	if(ccmp[2]||(ccmp[3]&0x3f)!=0x20||ccmp[3]>>6!=key->conf.keyidx)return EINVAL;
	uint64_t pn=ccmp[0]|((uint64_t)ccmp[1]<<8);
	for(unsigned i=0;i<4;i++)pn|=(uint64_t)ccmp[4+i]<<(16+8*i);
	if(pn<=key->rx_pn)return EALREADY;
	bool offloaded=key->offloaded&&(fc&0x000c)==IEEE80211_FTYPE_MGMT&&
		(IEEE80211_SKB_RXCB(skb)->flag&IEEE80211_RX_DECRYPTED);
	int r=offloaded?0:ccmp_crypt(key,skb,pn,false);
	if(r)return r;
	key->rx_pn=pn;
	memmove(skb->data+24,skb->data+32,skb->len-40);
	skb_trim(skb,skb->len-16);
	return 0;
}

static int bip_mic(struct ieee80211_key*key,struct sk_buff*skb,uint8_t digest[16]){
	size_t length=skb->len-4;
	uint8_t*data=malloc(length);
	if(!data)return ENOMEM;
	uint16_t fc=ieee80211_get_le16(skb->data)&~0x3800U;
	ieee80211_put_le16(data,fc);
	memcpy(data+2,skb->data+4,18);
	memcpy(data+20,skb->data+24,skb->len-24);
	if((fc&0x00fc)==IEEE80211_STYPE_BEACON){
		if(skb->len<54){free(data);return EINVAL;}
		memset(data+20,0,8);
	}
	memset(data+length-8,0,8);
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=key->conf.key,.key_length=16,
		.src=data,.length=length,.digest=digest,.digest_length=16};
	int ret=crypto_submit(&r);
	crypto_memzero(data,length);free(data);
	return ret;
}

int ieee80211_bip_protect(struct ieee80211_key*key,struct sk_buff*skb){
	if(!key||!key->valid||key->conf.cipher!=WLAN_CIPHER_SUITE_AES_CMAC)return ENOKEY;
	if(skb->len<26||skb_tailroom(skb)<18||skb_cloned(skb))return EINVAL;
	if(key->tx_pn==UINT64_C(0xffffffffffff))return EOVERFLOW;
	uint8_t*mmie=skb_put_zero(skb,18),digest[16];
	mmie[0]=76;mmie[1]=16;
	ieee80211_put_le16(mmie+2,key->conf.keyidx);
	uint64_t pn=++key->tx_pn;
	for(unsigned i=0;i<6;i++)mmie[4+i]=pn>>(8*i);
	int ret=bip_mic(key,skb,digest);
	if(!ret)memcpy(mmie+10,digest,8);
	crypto_memzero(digest,sizeof(digest));
	return ret;
}

int ieee80211_bip_verify(struct ieee80211_key*key,struct sk_buff*skb){
	if(!key||!key->valid||key->conf.cipher!=WLAN_CIPHER_SUITE_AES_CMAC)return ENOKEY;
	if(skb->len<44||skb_cloned(skb))return EINVAL;
	uint8_t*mmie=skb->data+skb->len-18,digest[16],different=0;
	if(mmie[0]!=76||mmie[1]!=16||ieee80211_get_le16(mmie+2)!=key->conf.keyidx)return EINVAL;
	uint64_t pn=0;
	for(unsigned i=0;i<6;i++)pn|=(uint64_t)mmie[4+i]<<(8*i);
	if(pn<=key->rx_pn)return EALREADY;
	int ret=bip_mic(key,skb,digest);
	if(ret)return ret;
	for(unsigned i=0;i<8;i++)different|=digest[i]^mmie[10+i];
	crypto_memzero(digest,sizeof(digest));
	if(different)return EBADMSG;
	key->rx_pn=pn;
	skb_trim(skb,skb->len-18);
	return 0;
}
