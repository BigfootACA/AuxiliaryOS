/* SPDX-License-Identifier: GPL-2.0-only */
#include"ieee80211_i.h"

static int ieee80211_set_country(struct wiphy*p,const uint8_t alpha2[2]){
	struct ieee80211_local*l=p->priv;
	return l->ops->set_country?l->ops->set_country(&l->hw,alpha2):EOPNOTSUPP;
}

static int ieee80211_set_indoor(struct wiphy*p,bool indoor){
	struct ieee80211_local*l=p->priv;
	return l->ops->set_indoor?l->ops->set_indoor(&l->hw,indoor):EOPNOTSUPP;
}

static int ieee80211_del_key(struct wiphy*p,struct wireless_dev*d,uint8_t index,bool pairwise){
	struct ieee80211_local*l=p->priv;
	if(index>=8||(pairwise&&index))return EINVAL;
	struct ieee80211_key*key=&l->keys[pairwise?0:index+1];
	if(!key->valid)return ENOENT;
	if(pairwise&&d->authorized&&l->ops->set_station_authorized){
		int r=l->ops->set_station_authorized(&l->hw,&l->vif,false);
		if(r)return r;
	}
	int r=key->offloaded?l->ops->set_key(&l->hw,DISABLE_KEY,&l->vif,&key->conf):0;
	if(!r){
		crypto_memzero(key,sizeof(*key));
		if(pairwise&&d->privacy)d->authorized=false;
		cfg80211_update_state(d);
	}
	return r;
}

void ieee80211_clear_keys(struct ieee80211_local*l){
	if(l->wdev.authorized&&l->ops->set_station_authorized)
		l->ops->set_station_authorized(&l->hw,&l->vif,false);
	for(unsigned i=0;i<ARRAY_SIZE(l->keys);i++)if(l->keys[i].valid){
		if(l->keys[i].offloaded)l->ops->set_key(&l->hw,DISABLE_KEY,&l->vif,&l->keys[i].conf);
		crypto_memzero(&l->keys[i],sizeof(l->keys[i]));
	}
}

static bool ieee80211_cipher_listed(const struct wiphy*p,uint32_t cipher){
	for(size_t i=0;i<p->n_ciphers;i++)
		if(p->ciphers[i]==cipher)
			return true;
	return false;
}

static int ieee80211_add_key(struct wiphy*p,struct wireless_dev*d,uint8_t index,bool pairwise,struct key_params*params){
	struct ieee80211_local*l=p->priv;
	(void)d;
	bool management=params->cipher==WLAN_CIPHER_SUITE_AES_CMAC;
	bool tkip=params->cipher==WLAN_CIPHER_SUITE_TKIP;
	size_t key_len=tkip?32:16;
	if(index>=8||(pairwise&&index)||(management?(pairwise||index<4):(index>=4||(params->cipher!=WLAN_CIPHER_SUITE_CCMP&&!tkip)))||
		params->key_len!=key_len||(params->seq_len&&params->seq_len!=6))return EOPNOTSUPP;
	/* TKIP only carries group traffic, and only through a driver that offers it. */
	if(tkip&&(pairwise||!index||!ieee80211_cipher_listed(p,params->cipher)))
		return EOPNOTSUPP;
	struct ieee80211_key*old=&l->keys[pairwise?0:index+1];
	/* Reinstalling the same key must not reset packet numbers. */
	if(old->valid&&old->conf.cipher==params->cipher&&old->conf.keylen==key_len&&
		!memcmp(old->conf.key,params->key,key_len))return 0;
	struct ieee80211_key key={.valid=true,.conf={
		.cipher=params->cipher,.keyidx=index,.keylen=key_len,.pairwise=pairwise,
	}};
	memcpy(key.conf.key,params->key,key_len);
	/* Like Linux without CAN_REPLACE_PTK0: a queued frame such as M4 must leave under the old TK. */
	if(pairwise&&old->valid&&(old->offloaded||l->hw.tx_encap_offload)&&l->ops->flush){
		/* Better to fail the rekey than to send a queued M4 under the new TK. */
		int flushed=l->ops->flush(&l->hw);
		if(flushed){
			crypto_memzero(&key,sizeof(key));
			return flushed;
		}
	}
	for(size_t i=0;i<params->seq_len;i++){
		key.rx_pn|=(uint64_t)params->seq[i]<<(8*i);
		key.conf.rx_pn[i]=params->seq[i];
	}
	for(unsigned i=0;i<ARRAY_SIZE(key.hw_rx_pn);i++)key.hw_rx_pn[i]=key.rx_pn;
	int r=l->ops->set_key?
		l->ops->set_key(&l->hw,SET_KEY,&l->vif,&key.conf):EOPNOTSUPP;
	key.offloaded=!r;
	/* Only CCMP has a software path here. */
	if(r==EOPNOTSUPP&&!l->hw.tx_encap_offload&&!tkip)r=0;
	if(!r){crypto_memzero(old,sizeof(*old));*old=key;}
	crypto_memzero(&key,sizeof(key));
	return r;
}

static int ieee80211_set_station(struct wiphy*p,struct wireless_dev*d,bool authorized){
	struct ieee80211_local*l=p->priv;
	if(authorized&&d->privacy&&!l->keys[0].valid)return ENOKEY;
	if(authorized&&d->mfp&&!l->keys[5].valid&&!l->keys[6].valid)return ENOKEY;
	return l->ops->set_station_authorized?l->ops->set_station_authorized(&l->hw,&l->vif,authorized):0;
}

static int ieee80211_control_port_tx(struct wiphy*p,struct wireless_dev*d,const uint8_t*data,size_t len,bool unencrypted){
	(void)d;
	return ieee80211_tx_ethernet(p->priv,data,len,true,unencrypted);
}

const struct cfg80211_ops mac80211_config_ops={
	.set_country=ieee80211_set_country,
	.set_indoor=ieee80211_set_indoor,
	.scan=ieee80211_scan,.abort_scan=ieee80211_abort_scan,
	.auth=ieee80211_mgd_auth,.assoc=ieee80211_mgd_assoc,.disconnect=ieee80211_mgd_deauth,
	.add_key=ieee80211_add_key,.del_key=ieee80211_del_key,.set_station=ieee80211_set_station,
	.control_port_tx=ieee80211_control_port_tx,
};
