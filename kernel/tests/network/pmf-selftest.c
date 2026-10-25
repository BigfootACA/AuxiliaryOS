/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "pmf-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include"../../network/mac80211/ieee80211_i.h"

static int pmf_selftest(void){
	uint8_t frame[26]={0xc0,0,0,0,2,0,0,0,0,2,2,0,0,0,0,1,2,0,0,0,0,1,0,0,3,0};
	struct ieee80211_key tx={.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_CCMP,.keylen=16,.pairwise=true}},rx=tx;
	struct sk_buff*skb=alloc_skb(80,GFP_KERNEL),*copy=NULL,*bad=NULL;
	int ret=EIO;
	if(!skb)return ENOMEM;
	skb_put_data(skb,frame,sizeof(frame));
	if(ieee80211_ccmp_encrypt(&tx,skb))goto out;
	copy=skb_copy(skb,GFP_KERNEL);bad=skb_copy(skb,GFP_KERNEL);
	if(!copy||!bad)goto out;
	bad->data[bad->len-1]^=1;
	if(ieee80211_ccmp_decrypt(&rx,bad)!=EBADMSG||rx.rx_pn)goto out;
	if(ieee80211_ccmp_decrypt(&rx,skb)||rx.rx_pn!=1||skb->len!=sizeof(frame)||memcmp(skb->data+24,frame+24,2))goto out;
	if(ieee80211_ccmp_decrypt(&rx,copy)!=EALREADY)goto out;
	kfree_skb(copy);copy=NULL;kfree_skb(bad);bad=NULL;
	skb_trim(skb,0);frame[4]=0xff;
	memset(frame+4,0xff,6);skb_put_data(skb,frame,sizeof(frame));
	tx=(struct ieee80211_key){.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_AES_CMAC,.keyidx=4,.keylen=16}};
	rx=tx;
	if(ieee80211_bip_protect(&tx,skb))goto out;
	copy=skb_copy(skb,GFP_KERNEL);bad=skb_copy(skb,GFP_KERNEL);
	if(!copy||!bad)goto out;
	bad->data[bad->len-1]^=1;
	if(ieee80211_bip_verify(&rx,bad)!=EBADMSG||rx.rx_pn)goto out;
	if(ieee80211_bip_verify(&rx,skb)||rx.rx_pn!=1||skb->len!=sizeof(frame)||memcmp(skb->data,frame,sizeof(frame)))goto out;
	if(ieee80211_bip_verify(&rx,copy)!=EALREADY)goto out;
	kfree_skb(copy);copy=NULL;kfree_skb(bad);bad=NULL;
	skb_trim(skb,0);frame[0]=0x80;
	skb_put_data(skb,frame,24);skb_put_zero(skb,12);
	tx=(struct ieee80211_key){.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_AES_CMAC,.keyidx=6,.keylen=16}};
	rx=tx;
	if(ieee80211_bip_protect(&tx,skb))goto out;
	copy=skb_copy(skb,GFP_KERNEL);bad=skb_copy(skb,GFP_KERNEL);
	if(!copy||!bad)goto out;
	bad->data[32]^=1;
	if(ieee80211_bip_verify(&rx,bad)!=EBADMSG||rx.rx_pn)goto out;
	skb->data[24]^=1;
	if(ieee80211_bip_verify(&rx,skb)||rx.rx_pn!=1||skb->len!=36)goto out;
	if(ieee80211_bip_verify(&rx,copy)!=EALREADY)goto out;
	ret=0;
out:
	kfree_skb(skb);kfree_skb(copy);kfree_skb(bad);
	crypto_memzero(&tx,sizeof(tx));crypto_memzero(&rx,sizeof(rx));
	if(!ret)log_info("PMF unicast CCMP and BIP-CMAC corruption/replay checks passed");
	return ret;
}
REGISTER_DRIVER_SELFTEST(pmf,"pmf","PMF CCMP and BIP-CMAC authentication",pmf_selftest,SELFTEST_DEFAULT);
