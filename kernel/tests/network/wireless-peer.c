/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "wireless-peer"
#include"wireless-peer.h"
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/net/ipv4.h>
#include<kernel/crypt/hash.h>
#include<kernel/crypt/hwrng.h>
#include<kernel/tests/selftest.h>

static const uint8_t peer_ies[]={0,9,'a','u','x','-','h','w','s','i','m',1,4,0x82,0x84,0x8b,0x96,3,1,1};
static const uint8_t peer_wmm[]={221,24,0,0x50,0xf2,2,1,1,0,0,
	3,0xa4,0,0,0x27,0xa4,0,0,0x42,0x43,94,0,0x62,0x32,47,0};
static const uint8_t peer_rsn[]={48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,2,0,0};
static const uint8_t peer_sha256_rsn[]={48,20,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,6,0,0};
static const uint8_t peer_sae_rsn[]={48,26,1,0,0,15,172,4,1,0,0,15,172,4,1,0,0,15,172,8,0xc0,0,0,0,0,15,172,6};

static const uint8_t peer_mixed_rsn[]={48,24,1,0,0,15,172,2,2,0,0,15,172,4,0,15,172,2,1,0,0,15,172,2,0,0};
static const uint8_t peer_tkip_rsn[]={48,20,1,0,0,15,172,2,1,0,0,15,172,2,1,0,0,15,172,2,0,0};
static const uint8_t peer_mixed_mfpr_rsn[]={48,24,1,0,0,15,172,2,2,0,0,15,172,4,0,15,172,2,1,0,0,15,172,2,0xc0,0};

static const uint8_t*peer_rsn_data(struct wireless_peer*p,size_t*length){
	if(p->tkip==1){
		*length=sizeof(peer_mixed_rsn);
		return peer_mixed_rsn;
	}
	if(p->tkip==2){
		*length=sizeof(peer_tkip_rsn);
		return peer_tkip_rsn;
	}
	if(p->tkip==3){
		*length=sizeof(peer_mixed_mfpr_rsn);
		return peer_mixed_mfpr_rsn;
	}
	*length=p->sae_mode?sizeof(peer_sae_rsn):sizeof(peer_rsn);
	return p->sae_mode?peer_sae_rsn:p->sha256?peer_sha256_rsn:peer_rsn;
}
static struct sk_buff*peer_frame(struct wireless_peer*p,uint16_t type,const uint8_t*dest,size_t len);

static void peer_pmf_probe(struct wireless_peer*p,bool disconnect){
	static const uint8_t broadcast[6]={255,255,255,255,255,255};
	struct sk_buff*frame;
	if(disconnect){
		frame=peer_frame(p,IEEE80211_STYPE_DEAUTH,broadcast,2);
		if(!frame)return;
		frame->data[24]=3;
		if(ieee80211_bip_protect(&p->igtk,frame)){kfree_skb(frame);return;}
		mac80211_hwsim_xmit(p->radio,frame);
		return;
	}
	frame=peer_frame(p,IEEE80211_STYPE_DEAUTH,p->station,2);
	if(frame){frame->data[24]=3;mac80211_hwsim_xmit(p->radio,frame);}
	frame=peer_frame(p,IEEE80211_STYPE_DEAUTH,broadcast,2);
	if(frame){
		frame->data[24]=3;
		if(ieee80211_bip_protect(&p->igtk,frame))kfree_skb(frame);
		else{frame->data[frame->len-1]^=1;mac80211_hwsim_xmit(p->radio,frame);}
	}
	frame=peer_frame(p,0x00d0,p->station,4);
	if(!frame)return;
	memcpy(frame->data+24,"\10\1\x12\x34",4);
	if(ieee80211_ccmp_encrypt(&p->key,frame)){kfree_skb(frame);return;}
	struct sk_buff*copy=skb_copy(frame,GFP_KERNEL);
	mac80211_hwsim_xmit(p->radio,frame);
	if(copy)mac80211_hwsim_xmit(p->radio,copy);
}

static struct sk_buff*peer_sae_auth(struct wireless_peer*p,struct sk_buff*skb){
	const uint8_t*frame=skb->data;
	if(skb->len<30||frame[24]!=3||frame[25]||frame[27]||frame[29])return NULL;
	unsigned transaction=frame[26];
	if(frame[28]!=(p->h2e&&transaction==1?126:0))return NULL;
	uint8_t commit[98],confirm[34];size_t length=0,confirm_len=0;
	if(transaction==1){
		uint8_t input[98];
		if(p->token_mode){
			if(skb->len==128){
				struct sk_buff*reply=peer_frame(p,IEEE80211_STYPE_AUTH,frame+10,24);
				if(reply){
					reply->data[24]=3;reply->data[26]=1;reply->data[28]=76;reply->data[30]=19;
					if(p->bad_token)reply->data[30]=20;
					memcpy(reply->data+32,p->token,sizeof(p->token));
				}
				return reply;
			}
			if(skb->len!=144||memcmp(frame+32,p->token,sizeof(p->token)))return NULL;
			memcpy(input,frame+30,2);memcpy(input+2,frame+48,96);
		}else{if(skb->len!=128)return NULL;memcpy(input,frame+30,98);}
		crypto_sae_free(p->sae);
		p->sae=crypto_sae_create_group(p->addr,frame+10,"password",8,19,p->h2e,"aux-hwsim",9);
		p->authenticated=p->associated=p->handshake=false;p->handshake_stage=0;
		p->key.valid=false;p->key.rx_pn=p->key.tx_pn=0;
		memcpy(p->station,frame+10,6);
		if(!p->sae||hwrng_read_random(p->anonce,32,false)||
			crypto_sae_commit(p->sae,commit,sizeof(commit),&length)||
			crypto_sae_process(p->sae,input,sizeof(input),confirm,sizeof(confirm),&confirm_len))return NULL;
	}else if(transaction==2&&p->sae&&!memcmp(p->station,frame+10,6)){
		if(crypto_sae_confirm(p->sae,frame+30,skb->len-30,p->pmk))return NULL;
		if(crypto_sae_pmkid(p->sae,p->pmkid))return NULL;
		memcpy(confirm,p->sae_confirm,sizeof(confirm));
		confirm_len=34;
		p->authenticated=true;
	}else return NULL;
	const uint8_t*payload=transaction==1?commit:confirm;
	if(transaction==1)memcpy(p->sae_confirm,confirm,sizeof(confirm));
	size_t payload_len=transaction==1?length:confirm_len;
	struct sk_buff*reply=peer_frame(p,IEEE80211_STYPE_AUTH,p->station,6+payload_len);
	if(reply){
		reply->data[24]=3;reply->data[26]=transaction;reply->data[28]=p->h2e&&transaction==1?126:0;
		memcpy(reply->data+30,payload,payload_len);
	}
	crypto_memzero(commit,sizeof(commit));crypto_memzero(confirm,sizeof(confirm));
	return reply;
}

static uint16_t peer_le16(const uint8_t*p){return p[0]|(p[1]<<8);}
static uint16_t peer_be16(const uint8_t*p){return (p[0]<<8)|p[1];}
static void peer_put_be16(uint8_t*p,uint16_t v){p[0]=v>>8;p[1]=v;}

static int peer_prf(const uint8_t*key,const uint8_t*data,size_t data_len,uint8_t*out,size_t out_len,bool sha256){
	uint8_t input[128],digest[20];
	int ret=0;
	if(sha256){
		uint8_t hash[32];
		for(unsigned block=1;out_len;block++){
			input[0]=block;input[1]=block>>8;
			memcpy(input+2,"Pairwise key expansion",22);
			memcpy(input+24,data,data_len);
			input[24+data_len]=0x80;input[25+data_len]=1;
			ret=crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA256,key,32,input,26+data_len,hash,32);
			if(ret)break;
			size_t n=MIN(out_len,(size_t)32);
			memcpy(out,hash,n);out+=n;out_len-=n;
		}
		crypto_memzero(input,sizeof(input));crypto_memzero(hash,sizeof(hash));
		return ret;
	}
	memcpy(input,"Pairwise key expansion",22);input[22]=0;memcpy(input+23,data,data_len);
	for(uint8_t i=0,pos=0;pos<out_len;i++){
		input[23+data_len]=i;
		ret=crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA1,key,32,input,24+data_len,digest,20);
		if(ret)break;
		size_t n=out_len-pos;if(n>20)n=20;memcpy(out+pos,digest,n);pos+=n;
	}
	crypto_memzero(input,sizeof(input));crypto_memzero(digest,sizeof(digest));
	return ret;
}

static int peer_ptk(struct wireless_peer*p){
	uint8_t data[76];
	if(memcmp(p->station,p->addr,6)<0)memcpy(data,p->station,6),memcpy(data+6,p->addr,6);
	else memcpy(data,p->addr,6),memcpy(data+6,p->station,6);
	if(memcmp(p->snonce,p->anonce,32)<0)memcpy(data+12,p->snonce,32),memcpy(data+44,p->anonce,32);
	else memcpy(data+12,p->anonce,32),memcpy(data+44,p->snonce,32);
	bool modern=p->sae_mode||p->sha256;
	int ret=peer_prf(p->pmk,data,sizeof(data),p->ptk,modern?48:sizeof(p->ptk),modern);
	crypto_memzero(data,sizeof(data));
	if(!ret){memcpy(p->key.conf.key,p->ptk+32,16);p->key.valid=true;p->key.conf.keylen=16;}
	return ret;
}

static int peer_key_mic(struct wireless_peer*p,const uint8_t*data,size_t length,uint8_t*out){
	if(!p->sae_mode&&!p->sha256)return crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA1,p->ptk,16,data,length,out,20);
	crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_CMAC,.key=p->ptk,.key_length=16,
		.src=data,.length=length,.digest=out,.digest_length=16};
	return crypto_submit(&r);
}

static bool peer_verify_mic(struct wireless_peer*p,const uint8_t*frame,size_t length){
	uint8_t copy[512],digest[20]={0},different=0;
	if(length>sizeof(copy)||frame[18]!=2)return false;
	memcpy(copy,frame,length);memset(copy+95,0,16);
	int ret=peer_key_mic(p,copy+14,length-14,digest);
	for(unsigned i=0;i<16;i++)different|=digest[i]^frame[95+i];
	crypto_memzero(copy,sizeof(copy));crypto_memzero(digest,sizeof(digest));
	return !ret&&!different;
}

static int peer_send_eapol(struct wireless_peer*p,uint16_t info){
	uint8_t frame[256]={0},digest[20],data[128]={0};
	size_t length=113;
	memcpy(frame,p->station,6);memcpy(frame+6,p->addr,6);frame[12]=0x88;frame[13]=0x8e;
	frame[14]=2;frame[15]=3;peer_put_be16(frame+16,95);
	uint8_t*k=frame+18;k[0]=2;peer_put_be16(k+1,p->sae_mode?(info&~7U):info);peer_put_be16(k+3,16);
	if(p->sha256)peer_put_be16(k+1,(info&~7U)|3);
	memcpy(k+5,p->replay,8);memcpy(k+13,p->anonce,32);
	if(info==0x008a){
		memcpy(frame+113,"\xdd\x14\0\x0f\xac\4",6);memcpy(frame+119,p->pmkid,16);
		length+=22;peer_put_be16(frame+111,22);peer_put_be16(frame+16,length-18);
	}
	if(info==0x010a)memcpy(k+13,p->anonce,32);
	if(info==0x030a)memcpy(k+13,p->anonce,32);
	if(info==0x13ca||info==0x1382){
		size_t rsn_len;
		const uint8_t*rsn=peer_rsn_data(p,&rsn_len);
		if(info==0x1382)rsn_len=0;
		memcpy(data,rsn,rsn_len);
		if(p->h2e&&rsn_len){memcpy(data+rsn_len,"\xf4\1\x20",3);rsn_len+=3;}
		uint8_t*kde=data+rsn_len;
		size_t gtk_len=p->tkip?32:16;
		memcpy(kde,"\xdd\x16\0\x0f\xac\1\1\0",8);
		kde[1]=6+gtk_len;
		memcpy(kde+8,p->gtk,gtk_len);
		size_t data_len=rsn_len+8+gtk_len;
		if(p->sae_mode){
			kde=data+data_len;
			memcpy(kde,"\xdd\x1c\0\x0f\xac\x09\4\0",8);
			memcpy(kde+14,p->igtk.conf.key,16);
			data_len+=30;
			kde=data+data_len;
			memcpy(kde,"\xdd\x1c\0\x0f\xac\x0a\6\0",8);
			memcpy(kde+14,p->bigtk.conf.key,16);data_len+=30;
		}
		if(data_len%8)data[data_len]=0xdd;
		data_len=round_up(data_len,8);
		crypto_request r={.algorithm=CRYPTO_ALGORITHM_AES_KW,.encrypt=true,.key=p->ptk+16,.key_length=16,
			.src=data,.dst=frame+113,.length=data_len,.output_length=data_len+8};
		int ret=crypto_submit(&r);
		crypto_memzero(data,sizeof(data));
		if(ret)return ret;
		peer_put_be16(frame+111,data_len+8);length+=data_len+8;
		peer_put_be16(frame+16,length-18);
	}
	if(info&0x100){
		if(peer_key_mic(p,frame+14,length-14,digest))return EIO;
		memcpy(frame+95,digest,16);
		if(p->tamper)frame[95]^=1;
	}
	int ret=wireless_peer_send(p,frame,length);
	crypto_memzero(frame,sizeof(frame));crypto_memzero(digest,sizeof(digest));
	return ret;
}

int wireless_peer_forge_m1(struct wireless_peer*p){
	uint8_t replay[8],anonce[32];
	int r=EIO;
	if(!p||!p->handshake)
		return EINVAL;
	memcpy(replay,p->replay,sizeof(replay));
	memcpy(anonce,p->anonce,sizeof(anonce));
	/* Far above any counter the AP will use, so its own later M1s are lower. */
	memset(p->replay,0xff,7);
	p->replay[7]=0xfe;
	if(!hwrng_read_random(p->anonce,sizeof(p->anonce),false))
		r=peer_send_eapol(p,0x008a);
	memcpy(p->replay,replay,sizeof(replay));
	memcpy(p->anonce,anonce,sizeof(anonce));
	return r;
}

int wireless_peer_group_rekey(struct wireless_peer*p){
	if(!p||!p->handshake)
		return EINVAL;
	if(hwrng_read_random(p->gtk,sizeof(p->gtk),false))
		return EIO;
	p->group_stage=1;
	p->replay[7]++;
	return peer_send_eapol(p,0x1382);
}

int wireless_peer_ptk_rekey(struct wireless_peer*p){
	if(!p||!p->handshake||p->sae_mode||p->sha256)
		return EINVAL;
	if(hwrng_read_random(p->anonce,sizeof(p->anonce),false))
		return EIO;
	p->rekeying=true;
	p->handshake_stage=1;
	p->replay[7]++;
	return peer_send_eapol(p,0x008a);
}

int wireless_peer_resend_m3(struct wireless_peer*p){
	if(!p||!p->handshake||p->handshake_stage!=3)
		return EINVAL;
	p->replay[7]++;
	memcpy(p->m3_replay,p->replay,sizeof(p->m3_replay));
	return peer_send_eapol(p,0x13ca);
}

static void peer_eapol(struct wireless_peer*p,const uint8_t*frame,size_t len,bool protected){
	const uint8_t*k=frame+18;
	if(!p->secure||len<113||len>512||k[0]!=2||peer_be16(frame+16)!=len-18||
		peer_be16(frame+111)!=len-113||memcmp(frame,p->addr,6)||memcmp(frame+6,p->station,6))return;
	uint16_t info=peer_be16(k+1);
	if(p->sae_mode&&p->handshake&&len==113&&info==0x0908&&peer_verify_mic(p,frame,len)){
		peer_pmf_probe(p,true);return;
	}
	if(p->sae_mode){if(info&7)return;info|=2;}
	if(p->sha256){if((info&7)!=3)return;info=(info&~7U)|2;}
	if(info==0x030a&&p->handshake_stage==3&&!memcmp(frame+23,p->m3_replay,8)&&peer_verify_mic(p,frame,len)){
		p->msg4_retries++;p->msg4_retry_protected|=protected;
		complete(&p->handshake_retry_done);
		return;
	}
	if(info==0x010a&&p->handshake_stage==3){
		p->late_m2++;
		complete(&p->late_m2_done);
		return;
	}
	if(info==0x0f02&&p->handshake&&protected&&peer_verify_mic(p,frame,len)){
		p->mic_reports++;
		complete(&p->mic_report_done);
		return;
	}
	if(info==0x0302&&p->group_stage==1&&!memcmp(frame+23,p->replay,8)&&peer_verify_mic(p,frame,len)){
		p->group_stage=2;
		(void)peer_send_eapol(p,0x1382);
		complete(&p->group_done);
		log_debug("hwsim group rekey verified");return;
	}
	if(info==0x010a&&p->handshake_stage==1){
		if(len!=113+p->station_ie_len||memcmp(frame+113,p->station_ie,p->station_ie_len)||
			memcmp(frame+23,p->replay,8))return;
		memcpy(p->snonce,k+13,32);
		struct ieee80211_key old=p->key;
		if(peer_ptk(p))return;
		if(!peer_verify_mic(p,frame,len)){p->key.valid=false;return;}
		if(p->rekeying){
			/* The old TK stays in use until M4 arrives under it. */
			p->rekey_key=p->key;
			/* A new TK starts its packet numbers afresh. */
			p->rekey_key.tx_pn=p->rekey_key.rx_pn=0;
			memset(p->rekey_key.hw_rx_pn,0,sizeof(p->rekey_key.hw_rx_pn));
			p->key=old;
			crypto_memzero(&old,sizeof(old));
			p->handshake_stage=2;
			p->replay[7]++;
			(void)peer_send_eapol(p,0x13ca);
			return;
		}
		crypto_memzero(&old,sizeof(old));
		p->handshake_stage=2;
		p->replay[7]=2;
		p->replay[7]=3;p->tamper=true;(void)peer_send_eapol(p,0x13ca);p->tamper=false;
		p->replay[7]=1;(void)peer_send_eapol(p,0x13ca);p->replay[7]=2;
		(void)peer_send_eapol(p,0x13ca);
		(void)peer_send_eapol(p,0x13ca);
	}else if(info==0x030a&&p->handshake_stage==2&&p->key.valid&&
		!memcmp(frame+23,p->replay,8)&&peer_verify_mic(p,frame,len)){
		if(p->rekeying){
			if(!protected)
				return;
			p->key=p->rekey_key;
			crypto_memzero(&p->rekey_key,sizeof(p->rekey_key));
			p->rekeying=false;
			memcpy(p->m3_replay,frame+23,8);
			p->handshake_stage=3;
			p->ptk_rekeys++;
			complete(&p->rekey_done);
			return;
		}
		if(protected)return;
		p->handshake=true;
		p->msg4_protected=protected;
		memcpy(p->m3_replay,frame+23,8);
		p->handshake_stage=3;
		complete(&p->handshake_done);
		log_debug("hwsim %s authenticator completed four-way",p->sae_mode?"WPA3":"WPA2");
		p->group_stage=1;p->replay[7]=3;
		if(hwrng_read_random(p->gtk,sizeof(p->gtk),false))return;
		p->replay[7]=4;p->tamper=true;(void)peer_send_eapol(p,0x1382);p->tamper=false;p->replay[7]=3;
		(void)peer_send_eapol(p,0x1382);
	}
}

static struct sk_buff*peer_frame(struct wireless_peer*p,uint16_t type,const uint8_t*dest,size_t len){
	struct sk_buff*skb=alloc_skb(24+len+32,GFP_KERNEL);
	if(!skb)return NULL;
	struct ieee80211_hdr*h=skb_put_zero(skb,24+len);
	h->frame_control=htole16(type);
	h->seq_ctrl=htole16(p->seq++<<4);
	memcpy(h->addr1,dest,6);
	memcpy(h->addr2,p->addr,6);
	memcpy(h->addr3,p->addr,6);
	return skb;
}

int wireless_peer_send(struct wireless_peer*p,const uint8_t*data,size_t len){
	static const uint8_t snap[]={0xaa,0xaa,3,0,0,0};
	if(len<14)return EINVAL;
	bool qos=p->wmm&&p->wmm_requested&&!(data[0]&1)&&peer_be16(data+12)!=0x888e;
	unsigned header=qos?26:24;
	struct sk_buff*skb=peer_frame(p,IEEE80211_FTYPE_DATA|IEEE80211_FCTL_FROMDS|(qos?0x80:0),data,len-14+8+(qos?2:0));
	if(!skb)return ENOMEM;
	memcpy(skb->data+16,p->addr,6);
	memcpy(skb->data+header,snap,6);
	memcpy(skb->data+header+6,data+12,len-12);
	if(p->privacy&&(!len||peer_be16(data+12)!=0x888e)&&ieee80211_ccmp_encrypt(&p->key,skb)){kfree_skb(skb);return EIO;}
	return mac80211_hwsim_xmit(p->radio,skb);
}

static void peer_dhcp(struct wireless_peer*p,const uint8_t*data,size_t len){
	uint8_t out[14+20+8+300]={0};
	if(len<14+20+8+240||data[14]!=0x45||data[23]!=17)return;
	const uint8_t*udp=data+34,*bootp=udp+8;
	size_t n=peer_be16(udp+4);
	if(peer_be16(udp)!=68||peer_be16(udp+2)!=67||n>len-34||n<248||
		bootp[0]!=1||memcmp(bootp+236,"\x63\x82\x53\x63",4))return;
	uint8_t type=0;
	for(size_t off=240;off<n-8;){
		uint8_t id=bootp[off++];
		if(id==255)break;
		if(!id)continue;
		if(off==n-8)break;
		size_t size=bootp[off++];
		if(size>n-8-off)return;
		if(id==53&&size==1)type=bootp[off];
		off+=size;
	}
	if(type!=1&&type!=3)return;
	if(p->sae_mode&&type==1)peer_pmf_probe(p,false);
	memcpy(out,p->station,6);
	memcpy(out+6,p->addr,6);
	out[12]=8;
	uint8_t*ip=out+14,*reply=out+42;
	ip[0]=0x45;
	peer_put_be16(ip+2,sizeof(out)-14);
	ip[8]=64;ip[9]=17;
	memcpy(ip+12,"\x0a\x4d\0\1",4);
	memset(ip+16,255,4);
	uint16_t sum=internet_checksum(ip,20);
	memcpy(ip+10,&sum,2);
	peer_put_be16(ip+20,67);peer_put_be16(ip+22,68);
	peer_put_be16(ip+24,sizeof(out)-34);
	reply[0]=2;reply[1]=1;reply[2]=6;
	memcpy(reply+4,bootp+4,4);
	memcpy(reply+16,"\x0a\x4d\0\2",4);
	memcpy(reply+20,ip+12,4);
	memcpy(reply+28,p->station,6);
	memcpy(reply+236,"\x63\x82\x53\x63",4);
	uint8_t opts[]={53,1,type==1?2:5,54,4,10,77,0,1,1,4,255,255,255,0,
		3,4,10,77,0,1,51,4,0,0,14,16,255};
	memcpy(reply+240,opts,sizeof(opts));
	wireless_peer_send(p,out,sizeof(out));
}

static void peer_ethernet(struct wireless_peer*p,struct sk_buff*skb){
	uint8_t frame[1514];
	struct ieee80211_hdr*h=(void*)skb->data;
	bool protected=!!(le16toh(h->frame_control)&IEEE80211_FCTL_PROTECTED);
	if(protected&&ieee80211_ccmp_decrypt(&p->key,skb))return;
	if(!p->associated||memcmp(h->addr2,p->station,6)||skb->len<32||skb->len>1532||
		memcmp(skb->data+24,"\xaa\xaa\3\0\0\0",6))return;
	size_t len=skb->len-18;
	memcpy(frame,h->addr3,6);
	memcpy(frame+6,h->addr2,6);
	memcpy(frame+12,skb->data+30,skb->len-30);
	__atomic_add_fetch(&p->data,1,__ATOMIC_RELAXED);
	uint16_t proto=peer_be16(frame+12);
	if(p->privacy&&proto!=0x888e&&(!protected||(p->secure&&(!p->handshake||p->group_stage!=2))))return;
	if(proto==0x888e){
		peer_eapol(p,frame,len,protected);
		if(!p->secure){
			memcpy(frame,p->station,6);memcpy(frame+6,p->addr,6);
			wireless_peer_send(p,frame,len);
		}
	}else if(proto==0x88b5){
		memcpy(frame,p->station,6);
		memcpy(frame+6,p->addr,6);
		wireless_peer_send(p,frame,len);
	}else if(proto==0x0800){
		peer_dhcp(p,frame,len);
		if(len>=42&&frame[14]==0x45&&frame[23]==1&&frame[34]==8&&
			!memcmp(frame+30,"\x0a\x4d\0\1",4)){
			memcpy(frame,p->station,6);memcpy(frame+6,p->addr,6);
			memcpy(frame+30,frame+26,4);memcpy(frame+26,"\x0a\x4d\0\1",4);
			frame[34]=0;frame[36]=frame[37]=0;
			uint16_t sum=internet_checksum(frame+34,len-34);
			memcpy(frame+36,&sum,2);
			wireless_peer_send(p,frame,len);
			if(p->sae_mode)peer_pmf_probe(p,true);
		}
	}else if(proto==0x0806&&len>=42&&peer_be16(frame+20)==1&&
		!memcmp(frame+38,"\x0a\x4d\0\1",4)){
		memcpy(frame,p->station,6);memcpy(frame+6,p->addr,6);
		frame[21]=2;
		memcpy(frame+32,frame+22,6);memcpy(frame+38,frame+28,4);
		memcpy(frame+22,p->addr,6);memcpy(frame+28,"\x0a\x4d\0\1",4);
		wireless_peer_send(p,frame,len);
	}
}

static void peer_receive(void*priv,struct sk_buff*skb){
	struct wireless_peer*p=priv;
	struct ieee80211_hdr*h=(void*)skb->data;
	struct sk_buff*reply=NULL;
	if(skb->len<24)goto out;
	uint16_t fc=le16toh(h->frame_control);
	if(fc==IEEE80211_STYPE_PROBE_REQ){
		if(skb->len<26||!cfg80211_valid_ies(skb->data+24,skb->len-24)||
			skb->data[24]||(skb->data[25]&&(skb->data[25]!=9||memcmp(skb->data+26,peer_ies+2,9))))goto out;
		__atomic_add_fetch(&p->probes,1,__ATOMIC_RELAXED);
		size_t rsn_len=0;
		const uint8_t*rsn=peer_rsn_data(p,&rsn_len);
		if(!p->secure)rsn_len=0;
		if(!(reply=peer_frame(p,IEEE80211_STYPE_PROBE_RESP,h->addr2,
			12+sizeof(peer_ies)+rsn_len+(p->h2e?3:0)+(p->wmm?sizeof(peer_wmm):0))))goto out;
		reply->data[32]=100;reply->data[34]=1|(p->privacy?0x10:0);
		memcpy(reply->data+36,peer_ies,sizeof(peer_ies));
		if(rsn_len)memcpy(reply->data+36+sizeof(peer_ies),rsn,rsn_len);
		if(p->h2e)memcpy(reply->data+36+sizeof(peer_ies)+rsn_len,"\xf4\1\x20",3);
		if(p->wmm)memcpy(reply->data+36+sizeof(peer_ies)+rsn_len+(p->h2e?3:0),peer_wmm,sizeof(peer_wmm));
	}else if(memcmp(h->addr1,p->addr,6))goto out;
	else if(fc==IEEE80211_STYPE_AUTH){
		if(p->sae_mode){reply=peer_sae_auth(p,skb);goto transmit;}
		if(skb->len!=30||peer_le16(skb->data+24)||peer_le16(skb->data+26)!=1)goto out;
		__atomic_add_fetch(&p->auths,1,__ATOMIC_RELAXED);
		if(__atomic_load_n(&p->ignore_auth,__ATOMIC_RELAXED))goto out;
		p->authenticated=!__atomic_load_n(&p->reject_auth,__ATOMIC_RELAXED);
		p->associated=false;
		p->handshake=false;p->handshake_stage=0;
		if(p->secure){p->key.valid=false;p->key.tx_pn=p->key.rx_pn=0;}
		if(p->secure&&hwrng_read_random(p->anonce,sizeof(p->anonce),false))goto out;
		memcpy(p->station,h->addr2,6);
		if(p->secure){
			uint8_t input[20],digest[32];
			memcpy(input,"PMK Name",8);memcpy(input+8,p->addr,6);memcpy(input+14,p->station,6);
			int r=crypto_hmac(p->sha256?CRYPTO_ALGORITHM_HMAC_SHA256:CRYPTO_ALGORITHM_HMAC_SHA1,
				p->pmk,32,input,sizeof(input),digest,sizeof(digest));
			if(!r)memcpy(p->pmkid,digest,16);
			crypto_memzero(digest,sizeof(digest));
			if(r)goto out;
		}
		if(!(reply=peer_frame(p,IEEE80211_STYPE_AUTH,h->addr2,6)))goto out;
		reply->data[26]=2;reply->data[28]=p->authenticated?0:13;
	}else if(fc==IEEE80211_STYPE_ASSOC_REQ){
		if(skb->len<30||!p->authenticated||memcmp(h->addr2,p->station,6)||
			!cfg80211_valid_ies(skb->data+28,skb->len-28))goto out;
		p->wmm_requested=false;
		for(size_t off=28;off<skb->len;off+=skb->data[off+1]+2)
			if(skb->data[off]==221&&skb->data[off+1]==7&&
				!memcmp(skb->data+off+2,"\0\x50\xf2\2\0\1\0",7))p->wmm_requested=true;
		if(p->secure){
			size_t n;
			const uint8_t*rsn=peer_rsn_data(p,&n);
			memcpy(p->station_ie,rsn,n);
			/* Mixed networks: CCMP pairwise under a TKIP group. */
			if(p->tkip){
				n=sizeof(peer_rsn);
				memcpy(p->station_ie,peer_rsn,n);
				p->station_ie[7]=2;
			}
			if(p->sae_mode){
				memcpy(p->station_ie+40,p->station_ie+24,4);p->station_ie[22]=1;
				memcpy(p->station_ie+24,p->pmkid,16);p->station_ie[1]=42;n=44;
			}
			if(p->h2e){memcpy(p->station_ie+n,"\xf4\1\x20",3);n+=3;}
			p->station_ie_len=n;
			bool found=false;
			for(size_t off=28;off<skb->len;off+=skb->data[off+1]+2){
				if(skb->data[off]!=48)continue;
				if(skb->len-off<n||memcmp(skb->data+off,p->station_ie,n))goto out;
				found=true;
			}
			if(!found)goto out;
		}
		__atomic_add_fetch(&p->assocs,1,__ATOMIC_RELAXED);
		if(__atomic_load_n(&p->ignore_assoc,__ATOMIC_RELAXED))goto out;
		p->associated=true;
		if(!(reply=peer_frame(p,IEEE80211_STYPE_ASSOC_RESP,h->addr2,12+(p->wmm?sizeof(peer_wmm):0))))goto out;
		ieee80211_put_le16(reply->data+24,p->assoc_capability?:1);
		reply->data[28]=1;reply->data[29]=0xc0;
		memcpy(reply->data+30,peer_ies+11,6);
		if(p->wmm)memcpy(reply->data+36,peer_wmm,sizeof(peer_wmm));
	}else if((fc&~IEEE80211_FCTL_PROTECTED)==(IEEE80211_FTYPE_DATA|IEEE80211_FCTL_TODS))peer_ethernet(p,skb);
	else if(fc==IEEE80211_STYPE_DEAUTH){p->associated=false;p->authenticated=false;}
transmit:
		if(reply)mac80211_hwsim_xmit(p->radio,reply);
		if(p->secure&&fc==IEEE80211_STYPE_ASSOC_REQ&&p->associated){
			memset(p->replay,0,8);p->replay[7]=1;p->handshake_stage=1;
			(void)peer_send_eapol(p,0x008a);
		}
out:
	kfree_skb(skb);
}

struct wireless_peer*wireless_peer_create(void){
	static const uint8_t addr[]={2,0,0,0,0,1};
	struct wireless_peer*p=zalloc(sizeof(*p));
	if(!p)return NULL;
	completion_init(&p->handshake_done,"hwsim-handshake");
	completion_init(&p->handshake_retry_done,"hwsim-handshake-retry");
	completion_init(&p->group_done,"hwsim-group");
	completion_init(&p->mic_report_done,"hwsim-mic-report");
	completion_init(&p->late_m2_done,"hwsim-late-m2");
	completion_init(&p->rekey_done,"hwsim-ptk-rekey");
	memcpy(p->addr,addr,6);
	if(!(p->radio=mac80211_hwsim_peer(2412,peer_receive,p))){free(p);return NULL;}
	return p;
}

struct wireless_peer*wireless_peer_create_secure(void){
	struct wireless_peer*p=wireless_peer_create();
	if(p){
		p->privacy=true;
		p->secure=true;
		if(crypto_pbkdf2(CRYPTO_ALGORITHM_HMAC_SHA1,"password",8,"aux-hwsim",9,4096,p->pmk,sizeof(p->pmk))||
			hwrng_read_random(p->anonce,sizeof(p->anonce),false)||hwrng_read_random(p->gtk,sizeof(p->gtk),false)){
			wireless_peer_destroy(p);return NULL;
		}
		p->key=(struct ieee80211_key){.valid=false,.conf={
			.cipher=WLAN_CIPHER_SUITE_CCMP,.keylen=16,.pairwise=true,
		}};
	}
	return p;
}

void wireless_peer_destroy(struct wireless_peer*p){
	if(!p)return;
	mac80211_hwsim_peer_destroy(p->radio);
	crypto_sae_free(p->sae);
	crypto_memzero(p,sizeof(*p));
	free(p);
}

static bool hwsim_secure;
static bool hwsim_sae;
static bool hwsim_sha256;
static bool hwsim_h2e,hwsim_token,hwsim_bad_token;
REGISTER_CMDLINE(mac80211_hwsim_secure){
	.key="mac80211_hwsim_secure",.type=cmd_cb_bool,.target.boolean=&hwsim_secure,.val_len=sizeof(hwsim_secure),
};
REGISTER_CMDLINE(mac80211_hwsim_sha256){
	.key="mac80211_hwsim_sha256",.type=cmd_cb_bool,.target.boolean=&hwsim_sha256,.val_len=sizeof(hwsim_sha256),
};
REGISTER_CMDLINE(mac80211_hwsim_sae){
	.key="mac80211_hwsim_sae",.type=cmd_cb_bool,.target.boolean=&hwsim_sae,.val_len=sizeof(hwsim_sae),
};
REGISTER_CMDLINE(mac80211_hwsim_h2e){
	.key="mac80211_hwsim_h2e",.type=cmd_cb_bool,.target.boolean=&hwsim_h2e,.val_len=sizeof(hwsim_h2e),
};
REGISTER_CMDLINE(mac80211_hwsim_token){
	.key="mac80211_hwsim_token",.type=cmd_cb_bool,.target.boolean=&hwsim_token,.val_len=sizeof(hwsim_token),
};
REGISTER_CMDLINE(mac80211_hwsim_bad_token){
	.key="mac80211_hwsim_bad_token",.type=cmd_cb_bool,.target.boolean=&hwsim_bad_token,.val_len=sizeof(hwsim_bad_token),
};

static int wireless_hwsim_boot(void){
	static const uint8_t addr[]={2,0,0,0,0,2};
	struct wireless_peer*p=(hwsim_secure||hwsim_sae)?wireless_peer_create_secure():wireless_peer_create();
	int r=0;
	if(!p)return errno?:ENOMEM;
	p->sha256=hwsim_sha256;
	if(hwsim_sae){
		p->sae_mode=true;
		p->h2e=hwsim_h2e;p->token_mode=hwsim_token;
		p->bad_token=hwsim_bad_token;
		p->igtk=(struct ieee80211_key){.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_AES_CMAC,.keyidx=4,.keylen=16}};
		p->bigtk=(struct ieee80211_key){.valid=true,.conf={.cipher=WLAN_CIPHER_SUITE_AES_CMAC,.keyidx=6,.keylen=16}};
		if(hwrng_read_random(p->igtk.conf.key,16,false)||hwrng_read_random(p->bigtk.conf.key,16,false)||
			hwrng_read_random(p->token,sizeof(p->token),false)){
			r=errno?:EIO;
			wireless_peer_destroy(p);
			p=NULL;
		}
	}
	struct ieee80211_hw*hw=p?mac80211_hwsim_create(addr):NULL;
	if(!hw){wireless_peer_destroy(p);return r?:errno?:ENOMEM;}
	log_debug("hwsim station %s, test AP aux-hwsim",hw->wiphy->wdev->netdev->name);
	return 0;
}
REGISTER_DRIVER_SELFTEST(wireless_hwsim,"wireless-hwsim","mac80211 hwsim peer fixture",wireless_hwsim_boot,
	SELFTEST_DEFAULT|SELFTEST_EXPLICIT);
