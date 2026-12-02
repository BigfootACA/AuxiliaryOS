/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "cfg80211-rsn"
#include"core.h"
#include<kernel/core/log.h>
#include<kernel/crypt/rsn.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/time/timer.h>

enum rsn_phase{RSN_IDLE,RSN_SCAN,RSN_AUTH,RSN_ASSOC,RSN_M1,RSN_M3,RSN_READY,RSN_RETRY};
enum rsn_security{RSN_OPEN,RSN_PSK,RSN_SAE,RSN_PSK_SHA256};

struct cfg80211_rsn{
	enum rsn_phase phase;
	enum rsn_security security;
	bool enabled,raw_pmk,h2e,h2e_set,mfp,reconnect,have_replay,have_m1,pairwise_protected;
	unsigned attempts,tokens,auth_logged;
	int error,disconnect_error;
	uint8_t ssid[32],credential[255],pmk[32],pmkid[16],ptk[48];
	size_t ssid_len,credential_len;
	uint32_t frequency;
	/* Pairwise is always CCMP; a legacy AP may still use TKIP for group traffic. */
	uint32_t group_cipher;
	/* Our own replay counter for EAPOL-Key requests such as MIC failure reports. */
	uint8_t request[8];
	bool countermeasure;
	/* An unauthenticated M1 only ever yields a pending PTK; M3 commits it. */
	uint8_t tptk[48];
	bool ptk_valid;
	/* An M1 after authorization: the link stays READY while the new PTK is pending. */
	bool rekey;
	uint8_t anonce[32],snonce[32],replay[8],m1_replay[8],m3_replay[8];
	uint8_t ie[64],ap_ie[257],token[256];
	size_t ie_len,ap_ie_len,token_len;
	uint8_t ap_xe[18];
	size_t ap_xe_len;
};

static uint16_t rsn_be16(const uint8_t*p){return (p[0]<<8)|p[1];}
static uint16_t rsn_le16(const uint8_t*p){return p[0]|(p[1]<<8);}
static void rsn_put_be16(uint8_t*p,unsigned n){p[0]=n>>8;p[1]=n;}
static unsigned rsn_akm(struct cfg80211_rsn*s){return s->security==RSN_SAE?8:s->security==RSN_PSK_SHA256?6:2;}
static unsigned rsn_version(struct cfg80211_rsn*s){return s->security==RSN_SAE?0:s->security==RSN_PSK_SHA256?3:2;}
static void rsn_arm(struct wireless_dev*d,uint64_t ms){mod_delayed_work(system_wq,&d->rsn_work,ms);}

bool cfg80211_rsn_managed(struct wireless_dev*d){return d->rsn&&d->rsn->enabled;}

static void rsn_secret_clear(struct wireless_dev*d){
	struct cfg80211_rsn*s=d->rsn;
	crypto_sae_free(d->sae);d->sae=NULL;
	if(!s)return;
	crypto_memzero(s->pmk,sizeof(s->pmk));crypto_memzero(s->ptk,sizeof(s->ptk));
	crypto_memzero(s->snonce,sizeof(s->snonce));crypto_memzero(s->anonce,sizeof(s->anonce));
	crypto_memzero(s->pmkid,sizeof(s->pmkid));
	s->have_replay=s->have_m1=s->pairwise_protected=false;s->token_len=s->tokens=0;
	crypto_memzero(s->tptk,sizeof(s->tptk));
	s->ptk_valid=false;
	s->rekey=false;
}

void cfg80211_rsn_stop(struct wireless_dev*d){
	cancel_delayed_work(&d->rsn_work);
	rsn_secret_clear(d);
	if(d->rsn){crypto_memzero(d->rsn,sizeof(*d->rsn));}
}

void cfg80211_rsn_free(struct wireless_dev*d){
	cancel_delayed_work_sync(&d->rsn_work);
	cfg80211_rsn_stop(d);free(d->rsn);d->rsn=NULL;
}

void cfg80211_rsn_status(struct wireless_dev*d,ipcbus_writer*w){
	static const char*names[]={"idle","scanning","authenticating","associating","four-way","four-way","connected","reconnecting"};
	struct cfg80211_rsn*s=d->rsn;
	ipcbus_write_key(w,"authentication");ipcbus_write_string(w,s?names[s->phase]:"idle");
	ipcbus_write_key(w,"error");ipcbus_write_int(w,s?s->error:0);
}

void cfg80211_rsn_lost(struct wireless_dev*d,int error){
	struct cfg80211_rsn*s=d->rsn;
	if(!s||!s->enabled)return;
	error=s->disconnect_error?:error;s->disconnect_error=0;
	log_info("RSN phase %u failed: %s (%d)",s->phase,strerror(error),error);
	rsn_secret_clear(d);s->error=error;
	cancel_delayed_work(&d->rsn_work);
	if(s->reconnect&&s->attempts<3){s->phase=RSN_RETRY;rsn_arm(d,1000);}
	else{s->phase=RSN_IDLE;s->enabled=false;crypto_memzero(s->credential,sizeof(s->credential));}
	cfg80211_event(d,"ConnectFailed",error,NULL,0,false);
}

static void rsn_fail_reason(struct wireless_dev*d,int error,uint16_t reason){
	if(d->rsn)d->rsn->disconnect_error=error;
	if(!d->wiphy->ops->disconnect||d->wiphy->ops->disconnect(d->wiphy,d,reason))cfg80211_disconnected(d,reason);
	if(d->rsn){d->rsn->error=error;cfg80211_update_state(d);}
}

static void rsn_fail(struct wireless_dev*d,int error){
	rsn_fail_reason(d,error,15);
}

void cfg80211_rsn_timeout(struct wireless_dev*d){rsn_fail(d,ETIMEDOUT);}

static int rsn_scan(struct wireless_dev*d){
	struct cfg80211_rsn*s=d->rsn;
	struct cfg80211_scan_request req={.active=true,.ssid_len=s->ssid_len};
	memcpy(req.ssid,s->ssid,s->ssid_len);
	for(size_t i=0;i<d->wiphy->n_channels;i++){
		const struct ieee80211_channel*c=&d->wiphy->channels[i];
		if((!s->frequency||s->frequency==c->center_freq)&&
			!(c->flags&(IEEE80211_CHAN_DISABLED|IEEE80211_CHAN_NO_IR)))req.freqs[req.n_channels++]=c->center_freq;
	}
	s->phase=RSN_SCAN;s->attempts++;
	int r=cfg80211_start_scan(d->wiphy,&req);
	if(!r)rsn_arm(d,15000);
	return r;
}

static void rsn_timeout(work_struct*work){
	struct wireless_dev*d=container_of(to_delayed_work(work),struct wireless_dev,rsn_work);
	mutex_lock_uninterruptible(&d->wiphy->lock);
	struct cfg80211_rsn*s=d->rsn;
	if(!d->wiphy->closing&&s&&s->enabled){
		if(s->countermeasure){
			s->countermeasure=false;
			rsn_fail_reason(d,ECONNABORTED,14);
		}else if(s->phase==RSN_RETRY){int r=rsn_scan(d);if(r)cfg80211_rsn_lost(d,r);}
		else if(s->phase!=RSN_READY&&s->phase!=RSN_IDLE){
			if(d->wiphy->scanning&&d->wiphy->ops->abort_scan)d->wiphy->ops->abort_scan(d->wiphy);
			rsn_fail(d,ETIMEDOUT);
		}
	}
	mutex_unlock(&d->wiphy->lock);
}

void cfg80211_rsn_init(struct wireless_dev*d){INIT_DELAYED_WORK(&d->rsn_work,rsn_timeout);}

int cfg80211_rsn_connect(struct wireless_dev*d,ipcbus_view req){
	size_t len=0,security_len=0;
	const void*ssid=ipcbus_view_blob(ipcbus_view_get(req,"ssid"),&len);
	if(!ssid)ssid=ipcbus_view_string(ipcbus_view_get(req,"ssid"),&len);
	const char*security=ipcbus_view_string(ipcbus_view_get(req,"security"),&security_len);
	if(!ssid||!len||len>32||!security)return EINVAL;
	enum rsn_security mode;
	if(security_len==4&&!memcmp(security,"open",4))mode=RSN_OPEN;
	else if(security_len==3&&!memcmp(security,"psk",3))mode=RSN_PSK;
	else if(security_len==3&&!memcmp(security,"sae",3))mode=RSN_SAE;
	else if(security_len==10&&!memcmp(security,"psk-sha256",10))mode=RSN_PSK_SHA256;
	else return EOPNOTSUPP;
	const struct cfg80211_ops*ops=d->wiphy->ops;
	if(!ops->auth||!ops->assoc||!ops->disconnect)return EOPNOTSUPP;
	if(mode!=RSN_OPEN&&(!ops->add_key||!ops->set_station||!ops->control_port_tx))return EOPNOTSUPP;
	if(mode==RSN_SAE&&(!(d->wiphy->auth_types&(1U<<3))||!d->wiphy->mfp))return EOPNOTSUPP;
	ipcbus_view cred=ipcbus_view_get(req,"credential");
	size_t key_len=0,type_len=0;
	const uint8_t*key=ipcbus_view_blob(ipcbus_view_get(cred,"value"),&key_len);
	const char*type=ipcbus_view_string(ipcbus_view_get(cred,"type"),&type_len);
	bool raw=type&&type_len==3&&!memcmp(type,"pmk",3);
	if(mode!=RSN_OPEN){
		if(!key||!type||key_len>255)return EINVAL;
		if(raw){if(key_len!=32||mode==RSN_SAE)return EINVAL;}
		else if(type_len!=10||memcmp(type,"passphrase",10)||!key_len||
			(mode!=RSN_SAE&&(key_len<8||key_len>63)))return EINVAL;
	}else if(cred.at)return EINVAL;
	bool h2e=false,reconnect=true;
	ipcbus_view v=ipcbus_view_get(req,"h2e");
	bool h2e_set=v.at;
	if(v.at&&!ipcbus_view_bool(v,&h2e))return EINVAL;
	if(h2e&&mode!=RSN_SAE)return EINVAL;
	v=ipcbus_view_get(req,"reconnect");
	if(v.at&&!ipcbus_view_bool(v,&reconnect))return EINVAL;
	int64_t frequency=0;
	v=ipcbus_view_get(req,"frequency");
	if(v.at){
		if(!ipcbus_view_int(v,&frequency)||frequency<=0||frequency>UINT32_MAX)return EINVAL;
		const struct ieee80211_channel*c=ieee80211_get_channel(d->wiphy,frequency);
		if(!c||(c->flags&(IEEE80211_CHAN_DISABLED|IEEE80211_CHAN_NO_IR)))return EACCES;
	}
	if(d->state!=CFG80211_IDLE||d->wiphy->scanning)return EBUSY;
	if(!d->rsn&&!(d->rsn=zalloc(sizeof(*d->rsn))))return ENOMEM;
	cfg80211_rsn_stop(d);
	struct cfg80211_rsn*s=d->rsn;
	s->security=mode;s->enabled=true;s->reconnect=reconnect;s->h2e=h2e;s->raw_pmk=raw;
	s->h2e_set=h2e_set;
	s->frequency=frequency;
	memcpy(s->ssid,ssid,s->ssid_len=len);
	if(key)memcpy(s->credential,key,s->credential_len=key_len);
	int r=rsn_scan(d);
	if(r)cfg80211_rsn_stop(d);
	return r;
}

static const uint8_t*rsn_ie(const uint8_t*ies,size_t length,unsigned id){
	for(size_t off=0;off+2<=length;off+=ies[off+1]+2){
		if(ies[off+1]>length-off-2)return NULL;
		if(ies[off]==id)return ies+off;
	}
	return NULL;
}

static bool rsn_suite(const uint8_t*p,unsigned type){return !memcmp(p,"\0\x0f\xac",3)&&p[3]==type;}

static bool rsn_cipher_supported(const struct wiphy*w,uint32_t suite){
	for(size_t i=0;i<w->n_ciphers;i++)
		if(w->ciphers[i]==suite)
			return true;
	return false;
}

static bool rsn_profile(struct cfg80211_rsn*s,struct cfg80211_bss*b,bool*pmf,uint32_t*group){
	const uint8_t*ie=rsn_ie(b->ies,b->ie_len,48);
	if(s->security==RSN_OPEN)return !(b->capability&0x10)&&!ie;
	if(!(b->capability&0x10)||!ie||ie[1]<18)return false;
	const uint8_t*p=ie+2,*end=p+ie[1];
	if(rsn_le16(p)!=1)
		return false;
	/* TKIP is accepted only as the group cipher of a plain PSK network. */
	if(rsn_suite(p+2,4))
		*group=WLAN_CIPHER_SUITE_CCMP;
	else if(rsn_suite(p+2,2)&&s->security==RSN_PSK)
		*group=WLAN_CIPHER_SUITE_TKIP;
	else
		return false;
	p+=6;
	unsigned count=rsn_le16(p);p+=2;
	if(!count||count>(end-p)/4)return false;
	bool found=false;
	for(unsigned i=0;i<count;i++,p+=4)found|=rsn_suite(p,4);
	if(!found||end-p<2)return false;
	count=rsn_le16(p);p+=2;found=false;
	if(!count||count>(end-p)/4)return false;
	for(unsigned i=0;i<count;i++,p+=4)found|=rsn_suite(p,rsn_akm(s));
	if(!found)return false;
	unsigned caps=end-p>=2?rsn_le16(p):0;
	if((caps&0x40)&&!(caps&0x80))return false;
	*pmf=s->security==RSN_SAE||!!(caps&0x40);
	if(*pmf&&!(caps&0x80))return false;
	/* Management frame protection is never negotiated with a TKIP group. */
	if(*group==WLAN_CIPHER_SUITE_TKIP){
		if(caps&0x40)
			return false;
		*pmf=false;
	}
	if(end-p>=2)p+=2;
	if(end-p){
		if(end-p<2)return false;
		count=rsn_le16(p);p+=2;
		if(count>(end-p)/16)return false;
		p+=count*16;
		if(end-p&&((end-p)!=4||!rsn_suite(p,6)))return false;
	}
	return true;
}

static void rsn_assoc_ie(struct cfg80211_rsn*s){
	static const uint8_t base[]={48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
	memcpy(s->ie,base,sizeof(base));s->ie[19]=rsn_akm(s);s->ie_len=sizeof(base);
	if(s->group_cipher==WLAN_CIPHER_SUITE_TKIP)
		s->ie[7]=2;
	if(s->mfp){
		s->ie[20]=0xc0;s->ie[1]=26;
		memcpy(s->ie+22,"\0\0\0\x0f\xac\6",6);s->ie_len=28;
	}
	if(s->security==RSN_SAE){
		memcpy(s->ie+40,s->ie+24,4);s->ie[22]=1;
		memcpy(s->ie+24,s->pmkid,16);s->ie[1]=42;s->ie_len=44;
	}
	if(s->h2e){memcpy(s->ie+s->ie_len,"\xf4\1\x20",3);s->ie_len+=3;}
}

static int rsn_sae_tx(struct wireless_dev*d,unsigned transaction,const uint8_t*data,size_t length){
	uint8_t body[410];
	struct cfg80211_rsn*s=d->rsn;
	size_t token=transaction==1?s->token_len:0;
	if(length+token>sizeof(body)-4||length<2)return EINVAL;
	body[0]=transaction;body[1]=0;body[2]=transaction==1&&s->h2e?126:0;body[3]=0;
	if(token){memcpy(body+4,data,2);memcpy(body+6,s->token,token);memcpy(body+6+token,data+2,length-2);}
	else memcpy(body+4,data,length);
	struct cfg80211_auth_request req={.bss=&d->bss,.auth_type=3,.auth_data=body,.auth_data_len=4+length+token};
	int r=d->wiphy->ops->auth(d->wiphy,d,&req);
	crypto_memzero(body,sizeof(body));
	return r;
}

void cfg80211_rsn_scan_done(struct wireless_dev*d,bool aborted){
	struct cfg80211_rsn*s=d->rsn;
	if(!s||!s->enabled||s->phase!=RSN_SCAN)return;
	if(aborted){cfg80211_rsn_lost(d,ECANCELED);return;}
	struct cfg80211_bss*best=NULL;
	bool mfp=false;
	uint32_t best_group=WLAN_CIPHER_SUITE_CCMP;
	for(size_t i=0;i<d->wiphy->n_bss;i++){
		struct cfg80211_bss*b=&d->wiphy->bss[i];
		bool pmf=false;
		uint32_t group=WLAN_CIPHER_SUITE_CCMP;
		if((s->frequency&&s->frequency!=b->freq)||b->ssid_len!=s->ssid_len||memcmp(b->ssid,s->ssid,s->ssid_len)||
			timer_read_milliseconds()-b->seen>=30000||!rsn_profile(s,b,&pmf,&group))continue;
		const struct ieee80211_channel*c=ieee80211_get_channel(d->wiphy,b->freq);
		if(!c||(c->flags&(IEEE80211_CHAN_DISABLED|IEEE80211_CHAN_NO_IR))||(pmf&&!d->wiphy->mfp))continue;
		if(!rsn_cipher_supported(d->wiphy,group))
			continue;
		/* TKIP countermeasures keep every TKIP group network away for 60 s. */
		if(group==WLAN_CIPHER_SUITE_TKIP&&timer_read_milliseconds()<d->tkip_blocked_ms)
			continue;
		if(!best||b->signal>best->signal){
			best=b;
			mfp=pmf;
			best_group=group;
		}
	}
	if(!best){cfg80211_rsn_lost(d,ENOENT);return;}
	s->mfp=mfp;
	s->group_cipher=best_group;
	log_debug("RSN selected frequency %u AKM %u CCMP group %s PMF %u",best->freq,rsn_akm(s),
		best_group==WLAN_CIPHER_SUITE_TKIP?"TKIP":"CCMP",mfp);
	int r=0;
	if(s->security==RSN_SAE){
		const uint8_t*xe=rsn_ie(best->ies,best->ie_len,244);
		if(xe&&(!xe[1]||xe[1]>16||(xe[2]&15)+1!=xe[1])){
			cfg80211_rsn_lost(d,EPROTO);return;
		}
		if(!s->h2e_set)s->h2e=xe&&(xe[2]&0x20);
		s->ap_xe_len=0;
		if(s->h2e){
			if(!xe||!(xe[2]&0x20)){
				cfg80211_rsn_lost(d,EOPNOTSUPP);return;
			}
			memcpy(s->ap_xe,xe,s->ap_xe_len=xe[1]+2);
		}
		log_info("SAE group 19 %s, RSNXE %#x",s->h2e?"H2E":"hunting-and-pecking",xe?xe[2]:0);
		d->sae=crypto_sae_create_group(d->netdev->dev_addr,best->bssid,s->credential,s->credential_len,
			19,s->h2e,s->ssid,s->ssid_len);
		if(!d->sae)r=errno?:EKEYREJECTED;
	}else if(s->security!=RSN_OPEN){
		if(s->raw_pmk)memcpy(s->pmk,s->credential,32);
		else r=crypto_pbkdf2(CRYPTO_ALGORITHM_HMAC_SHA1,s->credential,s->credential_len,s->ssid,s->ssid_len,4096,s->pmk,32);
		uint8_t input[20],digest[32];
		memcpy(input,"PMK Name",8);memcpy(input+8,best->bssid,6);memcpy(input+14,d->netdev->dev_addr,6);
		if(!r)r=crypto_hmac(s->security==RSN_PSK?CRYPTO_ALGORITHM_HMAC_SHA1:CRYPTO_ALGORITHM_HMAC_SHA256,
			s->pmk,32,input,sizeof(input),digest,sizeof(digest));
		if(!r)memcpy(s->pmkid,digest,16);
		crypto_memzero(digest,sizeof(digest));
	}
	if(r){cfg80211_rsn_lost(d,r);return;}
	if(s->security!=RSN_OPEN){
		const uint8_t*ie=rsn_ie(best->ies,best->ie_len,48);
		memcpy(s->ap_ie,ie,s->ap_ie_len=ie[1]+2);rsn_assoc_ie(s);
	}
	s->phase=RSN_AUTH;
	struct cfg80211_auth_request auth={.bss=best};
	if(s->security==RSN_SAE){
		uint8_t commit[146];size_t n;
		r=crypto_sae_commit(d->sae,commit,sizeof(commit),&n);
		d->bss=*best;d->auth_type=3;d->state=CFG80211_AUTHENTICATING;
		if(!r)r=rsn_sae_tx(d,1,commit,n);
		crypto_memzero(commit,sizeof(commit));
	}else r=cfg80211_authenticate(d,&auth);
	if(r)rsn_fail(d,r);else rsn_arm(d,5000);
	cfg80211_update_state(d);
}

static int rsn_associate(struct wireless_dev*d){
	struct cfg80211_rsn*s=d->rsn;
	s->phase=RSN_ASSOC;
	struct cfg80211_assoc_request req={.bss=&d->bss,.ie=s->ie,.ie_len=s->ie_len,
		.privacy=s->security!=RSN_OPEN,.mfp=s->mfp};
	int r=cfg80211_associate(d,&req);
	if(!r)rsn_arm(d,5000);
	return r;
}

bool cfg80211_rsn_auth(struct wireless_dev*d,const uint8_t*frame,size_t len,uint16_t status){
	struct cfg80211_rsn*s=d->rsn;
	if(!s||!s->enabled||s->phase!=RSN_AUTH)return false;
	log_info("RSN authentication algorithm %u status %u",d->auth_type,status);
	int r=0;
	if(s->security==RSN_SAE){
		if(len<30)return true;
		unsigned transaction=rsn_le16(frame+26);
		if(s->auth_logged++<8)log_info("SAE RX transaction %u body %zu counter %u status %u",
			transaction,len-30,len>=32?rsn_le16(frame+30):0,status);
		uint8_t output[146];size_t n=0;
		if(transaction==1&&status==76){
			if(len<=32||len>32+sizeof(s->token)||rsn_le16(frame+30)!=19||++s->tokens>2)r=EKEYREJECTED;
			else{
				memcpy(s->token,frame+32,s->token_len=len-32);
				r=crypto_sae_commit(d->sae,output,sizeof(output),&n);
				if(!r)r=rsn_sae_tx(d,1,output,n);
			}
		}else if(status!=(s->h2e&&transaction==1?126:0))r=EKEYREJECTED;
		else if(transaction==1){
			r=crypto_sae_process(d->sae,frame+30,len-30,output,sizeof(output),&n);
			if(!r)r=rsn_sae_tx(d,2,output,n);
		}else if(transaction==2){
			r=crypto_sae_confirm(d->sae,frame+30,len-30,s->pmk);
			if(r)log_info("SAE confirm validation failed: %s (%d)",strerror(r),r);
			if(!r)r=crypto_sae_pmkid(d->sae,s->pmkid);
			if(!r){
				crypto_sae_free(d->sae);d->sae=NULL;d->state=CFG80211_AUTHENTICATED;
				rsn_assoc_ie(s);
				r=rsn_associate(d);
			}
		}else r=EPROTO;
		crypto_memzero(output,sizeof(output));
	}else if(status)r=EKEYREJECTED;
	else{d->state=CFG80211_AUTHENTICATED;r=rsn_associate(d);}
	if(r)rsn_fail(d,r);
	return true;
}

void cfg80211_rsn_assoc(struct wireless_dev*d,uint16_t status){
	struct cfg80211_rsn*s=d->rsn;
	if(!s||!s->enabled||s->phase!=RSN_ASSOC)return;
	log_info("RSN association status %u PMF %u",status,s->mfp);
	if(status){rsn_fail(d,EKEYREJECTED);return;}
	s->phase=s->security==RSN_OPEN?RSN_READY:RSN_M1;
	if(s->phase==RSN_READY){cancel_delayed_work(&d->rsn_work);s->attempts=0;cfg80211_event(d,"Connected",0,NULL,0,false);}
	else rsn_arm(d,5000);
}

static int rsn_ptk(struct wireless_dev*d){
	struct cfg80211_rsn*s=d->rsn;
	uint8_t context[76];
	const uint8_t*own=d->netdev->dev_addr,*peer=d->bss.bssid;
	bool order=memcmp(own,peer,6)<0;
	memcpy(context,order?own:peer,6);memcpy(context+6,order?peer:own,6);
	order=memcmp(s->snonce,s->anonce,32)<0;
	memcpy(context+12,order?s->snonce:s->anonce,32);memcpy(context+44,order?s->anonce:s->snonce,32);
	int r=crypto_rsn_kdf(s->security==RSN_PSK?CRYPTO_ALGORITHM_HMAC_SHA1:CRYPTO_ALGORITHM_HMAC_SHA256,
		s->pmk,32,"Pairwise key expansion",context,sizeof(context),s->tptk,sizeof(s->tptk));
	crypto_memzero(context,sizeof(context));
	return r;
}

static int rsn_mic(struct cfg80211_rsn*s,const uint8_t*ptk,const void*data,size_t length,uint8_t*out){
	if(s->security==RSN_PSK)return crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA1,ptk,16,data,length,out,20);
	crypto_request req={.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=ptk,.key_length=16,
		.src=data,.length=length,.digest=out,.digest_length=16};
	return crypto_submit(&req);
}

static bool rsn_verify(struct cfg80211_rsn*s,const uint8_t*ptk,const uint8_t*frame,size_t length){
	uint8_t*copy=malloc(length),digest[20];
	if(!copy)return false;
	memcpy(copy,frame,length);memset(copy+95,0,16);
	int r=rsn_mic(s,ptk,copy+14,length-14,digest);
	bool ok=!r&&crypto_equal(digest,frame+95,16);
	crypto_memzero(copy,length);free(copy);crypto_memzero(digest,sizeof(digest));
	return ok;
}

static int rsn_reply(struct wireless_dev*d,const uint8_t*ptk,unsigned info,const uint8_t*replay,bool second){
	struct cfg80211_rsn*s=d->rsn;
	uint8_t frame[177]={0},digest[20];
	size_t n=second?s->ie_len:0;
	memcpy(frame,d->bss.bssid,6);memcpy(frame+6,d->netdev->dev_addr,6);
	frame[12]=0x88;frame[13]=0x8e;frame[14]=2;frame[15]=3;
	rsn_put_be16(frame+16,95+n);frame[18]=2;rsn_put_be16(frame+19,info|rsn_version(s));
	memcpy(frame+23,replay,8);
	if(second){memcpy(frame+31,s->snonce,32);memcpy(frame+113,s->ie,n);}
	rsn_put_be16(frame+111,n);
	int r=rsn_mic(s,ptk,frame+14,99+n,digest);
	if(!r){
		memcpy(frame+95,digest,16);
		bool unencrypted=info!=0x300&&info!=0xf00&&!s->pairwise_protected;
		r=d->wiphy->ops->control_port_tx?d->wiphy->ops->control_port_tx(d->wiphy,d,frame,113+n,unencrypted):EOPNOTSUPP;
	}
	crypto_memzero(frame,sizeof(frame));crypto_memzero(digest,sizeof(digest));
	return r;
}

struct rsn_group_key{bool present;unsigned index,cipher;size_t key_len;uint8_t key[32],seq[6];};

static int rsn_install(struct wireless_dev*d,struct rsn_group_key*key){
	if(!key->present)return 0;
	struct key_params params={.cipher=key->cipher,.key=key->key,.key_len=key->key_len,.seq=key->seq,.seq_len=6};
	return d->wiphy->ops->add_key?d->wiphy->ops->add_key(d->wiphy,d,key->index,false,&params):EOPNOTSUPP;
}

static bool rsn_m1_data(struct cfg80211_rsn*s,const uint8_t*data,size_t length){
	if(!length)return true;
	return length==22&&data[0]==0xdd&&data[1]==20&&rsn_suite(data+2,4)&&
		crypto_equal(data+6,s->pmkid,16);
}

static int rsn_install_pairwise(struct wireless_dev*d,const uint8_t*ptk){
	struct key_params key={.cipher=WLAN_CIPHER_SUITE_CCMP,.key=ptk+32,.key_len=16};
	return d->wiphy->ops->add_key(d->wiphy,d,0,true,&key);
}

/* pairwise_later: a rekey installs the new TK only after M4 left under the old one. */
static int rsn_key_data(struct wireless_dev*d,const uint8_t*ptk,const uint8_t*frame,size_t length,
	bool pairwise,bool pairwise_later){
	struct cfg80211_rsn*s=d->rsn;
	struct rsn_group_key gtk={0},igtk={0},bigtk={0};
	size_t n=length-113;
	if(n<24||(n%8))return EPROTO;
	uint8_t*plain=malloc(n-8);
	if(!plain)return ENOMEM;
	crypto_request req={.algorithm=CRYPTO_ALGORITHM_AES_KW,.key=ptk+16,.key_length=16,
		.src=frame+113,.dst=plain,.length=n,.output_length=n-8};
	int r=crypto_submit(&req);
	if(r)goto out;
	bool have_ie=false,have_xe=false;
	for(size_t off=0;off<n-8;){
		const uint8_t*p=plain+off;
		size_t left=n-8-off;
		if(p[0]==0xdd&&(left==1||!p[1])){
			for(size_t i=1;i<left;i++)if(p[i]){r=EPROTO;goto out;}
			break;
		}
		if(left<2||p[1]>left-2){r=EPROTO;goto out;}
		size_t len=p[1]+2;
		if(p[0]==48){
			if(have_ie||len!=s->ap_ie_len||memcmp(p,s->ap_ie,len)){r=EKEYREJECTED;goto out;}
			have_ie=true;
		}else if(p[0]==244&&s->h2e){
			if(have_xe||len!=s->ap_xe_len||memcmp(p,s->ap_xe,len)){r=EKEYREJECTED;goto out;}
			have_xe=true;
		}else if(p[0]==0xdd&&p[1]>=4&&!memcmp(p+2,"\0\x0f\xac",3)){
			unsigned type=p[5];
			struct rsn_group_key*k=NULL;
			if(type==1){
				size_t key_len=s->group_cipher==WLAN_CIPHER_SUITE_TKIP?32:16;
				if(len!=8+key_len||gtk.present||p[6]&~7U||p[7]){r=EPROTO;goto out;}
				k=&gtk;k->index=p[6]&3;k->cipher=s->group_cipher;
				k->key_len=key_len;
				memcpy(k->key,p+8,16);
				/* Our Rx MIC key is the authenticator's Tx half. */
				if(key_len==32){
					memcpy(k->key+16,p+8+24,8);
					memcpy(k->key+24,p+8+16,8);
				}
				memcpy(k->seq,frame+79,6);
			}else if(type==9||type==10){
				k=type==9?&igtk:&bigtk;
				unsigned index=len>=8?rsn_le16(p+6):0;
				if(len!=30||k->present||!s->mfp||index<(type==9?4:6)||index>(type==9?5:7)){r=EPROTO;goto out;}
				k->index=index;k->cipher=WLAN_CIPHER_SUITE_AES_CMAC;
				k->key_len=16;
				memcpy(k->seq,p+8,6);memcpy(k->key,p+14,16);
			}
			if(k)k->present=true;
		}
		off+=len;
	}
	if((pairwise&&(!have_ie||(s->h2e&&!have_xe)))||!gtk.present||
		(pairwise&&s->mfp&&!igtk.present)){r=EKEYREJECTED;goto out;}
	if(!d->wiphy->ops->add_key){r=EOPNOTSUPP;goto out;}
	if(pairwise&&!pairwise_later)
		r=rsn_install_pairwise(d,ptk);
	if(!r)r=rsn_install(d,&gtk);
	if(!r)r=rsn_install(d,&igtk);
	if(!r)r=rsn_install(d,&bigtk);
out:
	crypto_memzero(plain,n-8);free(plain);
	crypto_memzero(&gtk,sizeof(gtk));crypto_memzero(&igtk,sizeof(igtk));crypto_memzero(&bigtk,sizeof(bigtk));
	return r;
}

void cfg80211_rsn_rx(struct wireless_dev*d,const uint8_t*frame,size_t length){
	struct cfg80211_rsn*s=d->rsn;
	if(!s||!s->enabled||s->security==RSN_OPEN||d->state!=CFG80211_ASSOCIATED||
		length<113||length>2048||memcmp(frame,d->netdev->dev_addr,6)||memcmp(frame+6,d->bss.bssid,6)||
		frame[12]!=0x88||frame[13]!=0x8e||(frame[14]!=1&&frame[14]!=2)||frame[15]!=3||
		frame[18]!=2||rsn_be16(frame+16)!=length-18||rsn_be16(frame+111)!=length-113)return;
	/* A pending countermeasure disconnect must not be re-armed or cancelled. */
	if(s->countermeasure)
		return;
	unsigned info=rsn_be16(frame+19);
	if((info&7)!=rsn_version(s))return;
	unsigned flags=info&~7U;
	const uint8_t*counter=frame+23;
	int cmp=s->have_replay?memcmp(counter,s->replay,8):1;
	int r=0;
	if(flags==0x88){
		if(!rsn_m1_data(s,frame+113,length-113)||rsn_be16(frame+21)!=16||cmp<=0)return;
		bool rekey=s->phase==RSN_READY||s->rekey;
		bool repeat=s->have_m1&&(s->phase==RSN_M3||s->rekey)&&
			!memcmp(counter,s->m1_replay,8)&&!memcmp(frame+31,s->anonce,32);
		if(!repeat){
			/*
			 * After authorization an M1 is unauthenticated, so only the MIC-checked counter
			 * may judge it; each new one just replaces the pending PTK. A forged M1 between
			 * a genuine M1 and its M3 therefore fails that rekey, as in wpa_supplicant: the
			 * protocol allows this DoS, and per-M1 pending PTKs are not kept.
			 */
			if(!rekey&&s->have_m1&&memcmp(counter,s->m1_replay,8)<=0)return;
			uint8_t zero[32]={0};if(crypto_equal(frame+31,zero,32))return;
			s->pairwise_protected=d->authorized;
			r=hwrng_read_random(s->snonce,32,false);
			memcpy(s->anonce,frame+31,32);memcpy(s->m1_replay,counter,8);s->have_m1=true;
			if(!r)r=rsn_ptk(d);
		}
		/* After authorization this is a rekey: no timeout of ours tears the link down. */
		if(!r&&rekey)
			s->rekey=true;
		else if(!r){
			s->phase=RSN_M3;
			rsn_arm(d,5000);
		}
		if(!r)r=rsn_reply(d,s->tptk,0x108,counter,true);
	}else if(flags==0x13c8){
		/* A retransmitted M3 after READY verifies with the committed PTK. */
		bool pending=s->phase==RSN_M3||(s->rekey&&cmp>0);
		const uint8_t*ptk=pending?s->tptk:s->ptk;
		if(!s->have_m1||rsn_be16(frame+21)!=16||memcmp(frame+31,s->anonce,32)||
			memcmp(counter,s->m1_replay,8)<=0||cmp<0||!rsn_verify(s,ptk,frame,length))return;
		if(!cmp){
			if(s->phase==RSN_READY&&!memcmp(counter,s->m3_replay,8))r=rsn_reply(d,s->ptk,0x308,counter,false);
			else return;
		}else if(!pending){
			/* An AP that lost M4 resends M3 with a higher counter: answer it, keys unchanged. */
			if(s->phase!=RSN_READY)return;
			r=rsn_reply(d,s->ptk,0x308,counter,false);
			if(!r){
				memcpy(s->replay,counter,8);
				memcpy(s->m3_replay,counter,8);
			}
		}else{
			bool rekey=s->rekey;
			r=rsn_key_data(d,s->tptk,frame,length,true,rekey);
			if(!r)r=rsn_reply(d,s->tptk,0x308,counter,false);
			/* The AP switches to the new TK only after reading M4 under the old one. */
			if(!r&&rekey)
				r=rsn_install_pairwise(d,s->tptk);
			if(!r)r=d->wiphy->ops->set_station?d->wiphy->ops->set_station(d->wiphy,d,true):EOPNOTSUPP;
			if(!r){
				memcpy(s->ptk,s->tptk,sizeof(s->ptk));
				crypto_memzero(s->tptk,sizeof(s->tptk));
				s->ptk_valid=true;
				s->rekey=false;
				memcpy(s->replay,counter,8);memcpy(s->m3_replay,counter,8);s->have_replay=true;
				s->phase=RSN_READY;s->attempts=0;s->error=0;d->authorized=true;
				cancel_delayed_work(&d->rsn_work);cfg80211_event(d,"Connected",0,NULL,0,false);
			}
		}
	}else if(flags==0x1380){
		if(s->phase!=RSN_READY||cmp<0||!rsn_verify(s,s->ptk,frame,length))return;
		if(cmp>0){r=rsn_key_data(d,s->ptk,frame,length,false,false);if(!r)memcpy(s->replay,counter,8);}
		if(!r)r=rsn_reply(d,s->ptk,0x300,counter,false);
	}
	if(r)rsn_fail(d,r);
}

void cfg80211_michael_mic_failure(struct wireless_dev*d,const uint8_t*addr,unsigned keyidx,uint64_t tsc){
	struct cfg80211_rsn*s=d->rsn;
	/* Every failure counts while a TKIP group is in use, whatever the handshake state. */
	if(!s||!s->enabled||s->group_cipher!=WLAN_CIPHER_SUITE_TKIP||
		d->state!=CFG80211_ASSOCIATED||!addr||memcmp(addr,d->bss.bssid,6))
		return;
	/* Once triggered, later failures must not postpone the disconnect. */
	if(s->countermeasure)
		return;
	uint64_t now=timer_read_milliseconds();
	bool repeated=d->mic_failure_ms&&now-d->mic_failure_ms<60000;
	d->mic_failure_ms=now;
	log_error("RSN Michael MIC failure on group key %u, TSC %llu%s",keyidx,
		(unsigned long long)tsc,repeated?"; TKIP countermeasures for 60 s":"");
	/* Error and Request with MIC and Secure, as a group key failure report. */
	int r=ENOKEY;
	if(s->ptk_valid){
		for(int i=7;i>=0;i--)
			if(++s->request[i])
				break;
		r=rsn_reply(d,s->ptk,0xf00,s->request,false);
	}
	cfg80211_event(d,"MichaelMicFailure",r,NULL,0,false);
	if(!repeated)
		return;
	d->tkip_blocked_ms=now+60000;
	s->reconnect=false;
	s->countermeasure=true;
	/* Let the report leave before disassociating. */
	rsn_arm(d,100);
}
