// SPDX-License-Identifier: GPL-2.0-only
/*
 * In-kernel TFTP-over-QRTR server (Service ID 4096) for Qualcomm remoteprocs.
 *
 * Implements RFC 1350/2347 RRQ/WRQ/OACK/DATA/ACK/ERROR over QRTR, serving
 * read-only firmware files from Qualcomm firmware partitions and read-write
 * scratch files from a bounded in-RAM store.
 */

#define TAG "qcom-tqftp"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/firmware/firmware.h>
#include<kernel/net/qrtr.h>
#include<kernel/soc/qcom/firmware.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>

#define TQFTP_SERVICE_ID 4096U
#define TQFTP_VERSION 1U
#define TQFTP_INSTANCE 0U
#define TQFTP_DEFAULT_BLKSIZE 512U
#define TQFTP_MAX_BLKSIZE 32768U
#define TQFTP_MAX_RW_FILES 64U
#define TQFTP_MAX_RW_FILE_SIZE (256U*1024U)
#define TQFTP_MAX_RW_TOTAL (2U*1024U*1024U)
#define TQFTP_MAX_SESSIONS 16U

#define TFTP_OP_RRQ 1U
#define TFTP_OP_WRQ 2U
#define TFTP_OP_DATA 3U
#define TFTP_OP_ACK 4U
#define TFTP_OP_ERROR 5U
#define TFTP_OP_OACK 6U

#define TFTP_ERR_NOT_FOUND 1U
#define TFTP_ERR_ACCESS 2U
#define TFTP_ERR_DISK_FULL 3U
#define TFTP_ERR_ILLEGAL 4U
#define TFTP_ERR_UNKNOWN_TID 5U

extern bool qcom_pdm_platform_supported(void);

struct tqftp_rw_file{
	char path[256];
	uint8_t*data;
	size_t size;
};

struct tqftp_session{
	struct tqftp_session*next;
	bool active;
	bool write;
	qrtr_address peer;
	qrtr_client*client;
	uint32_t blksize;
	uint32_t wsize;
	uint16_t block;
	char path[256];
	const firmware*fw;
	const uint8_t*ro_data;
	uint8_t*rw_buf;
	size_t rw_cap;
	size_t size;
	size_t offset;
	uint64_t timeout_ms;
	uint64_t deadline_ms;
	struct sk_buff_head rx;
};

static mutex tqftp_lock=mutex_initiator("qcom-tqftp");
static qrtr_client*tqftp_server_client;
static workqueue*tqftp_wq;
static struct sk_buff_head tqftp_rx;
static work_struct tqftp_rx_work;
static delayed_work tqftp_timeout_work;
static struct tqftp_session*tqftp_sessions;
static struct tqftp_rw_file tqftp_rw_files[TQFTP_MAX_RW_FILES];
static size_t tqftp_rw_total;
static void tqftp_session_destroy(struct tqftp_session*s);

static void tqftp_timeout_dispatch(work_struct*work){
	uint64_t now=timer_read_milliseconds();
	bool again=false;
	(void)work;
	for(struct tqftp_session**at=&tqftp_sessions;*at;){
		struct tqftp_session*s=*at;
		if(s->deadline_ms&&now>=s->deadline_ms){
			*at=s->next;
			tqftp_session_destroy(s);
			continue;
		}
		again=true;
		at=&s->next;
	}
	if(again)mod_delayed_work(tqftp_wq,&tqftp_timeout_work,1000);
}

static uint16_t get_be16(const uint8_t*p){
	return ((uint16_t)p[0]<<8)|p[1];
}

static void put_be16(uint8_t*p,uint16_t v){
	p[0]=v>>8;
	p[1]=v&0xffU;
}

static void tqftp_send_error(qrtr_client*client,const qrtr_address*peer,uint16_t code,const char*msg){
	uint8_t buf[128];
	size_t mlen=strlen(msg);
	if(mlen>sizeof(buf)-5)mlen=sizeof(buf)-5;
	put_be16(buf,TFTP_OP_ERROR);
	put_be16(buf+2,code);
	memcpy(buf+4,msg,mlen);
	buf[4+mlen]=0;
	(void)qrtr_send(client,peer,buf,5+mlen);
}

static void tqftp_send_ack(qrtr_client*client,const qrtr_address*peer,uint16_t block){
	uint8_t buf[4];
	put_be16(buf,TFTP_OP_ACK);
	put_be16(buf+2,block);
	(void)qrtr_send(client,peer,buf,sizeof(buf));
}

static struct tqftp_rw_file*tqftp_find_rw_locked(const char*path){
	for(size_t i=0;i<TQFTP_MAX_RW_FILES;i++)
		if(tqftp_rw_files[i].path[0]&&!strcmp(tqftp_rw_files[i].path,path))
			return &tqftp_rw_files[i];
	return NULL;
}

static int tqftp_store_rw(const char*path,const uint8_t*data,size_t size){
	struct tqftp_rw_file*slot=NULL;
	uint8_t*copy;
	if(size>TQFTP_MAX_RW_FILE_SIZE)return ENOSPC;
	copy=size?malloc(size):NULL;
	if(size&&!copy)return ENOMEM;
	if(size)memcpy(copy,data,size);
	mutex_lock_uninterruptible(&tqftp_lock);
	slot=tqftp_find_rw_locked(path);
	if(!slot){
		for(size_t i=0;i<TQFTP_MAX_RW_FILES;i++)
			if(!tqftp_rw_files[i].path[0]){slot=&tqftp_rw_files[i];break;}
	}
	if(!slot){
		mutex_unlock(&tqftp_lock);
		free(copy);
		return ENOSPC;
	}
	if(tqftp_rw_total-slot->size+size>TQFTP_MAX_RW_TOTAL){
		mutex_unlock(&tqftp_lock);
		free(copy);
		return ENOSPC;
	}
	tqftp_rw_total=tqftp_rw_total-slot->size+size;
	free(slot->data);
	strlcpy(slot->path,path,sizeof(slot->path));
	slot->data=copy;
	slot->size=size;
	mutex_unlock(&tqftp_lock);
	return 0;
}

static int tqftp_open_readonly(const char*path,const firmware**fw_out){
	const char*rel=path;
	const char*sub;
	int r;
	*fw_out=NULL;
	if(!strncmp(rel,"/readonly/",10))rel+=10;
	else if(rel[0]=='/')rel++;
	if(!rel[0]||strstr(rel,".."))return EINVAL;
	/* Strip leading firmware/ or vendor/firmware/ prefixes to match partition roots. */
	sub=rel;
	if(!strncmp(sub,"vendor/firmware_mnt/image/",26))sub+=26;
	else if(!strncmp(sub,"vendor/firmware/",16))sub+=16;
	else if(!strncmp(sub,"firmware/image/",15))sub+=15;
	else if(!strncmp(sub,"firmware/",9))sub+=9;
	else if(!strncmp(sub,"vendor/etc/",11))sub+=11;
	else if(!strncmp(sub,"dsp/",4))sub+=4;
	r=qcom_request_firmware_partitions(fw_out,sub,NULL);
	if(!r)return 0;
	r=request_firmware_partition(fw_out,"dsp","",sub,NULL);
	if(!r)return 0;
	r=request_firmware_partition(fw_out,"vendor","etc",sub,NULL);
	if(!r)return 0;
	r=request_firmware_partition(fw_out,"persist","",sub,NULL);
	if(!r)return 0;
	r=request_firmware_partition(fw_out,"vendor","",rel,NULL);
	if(!r)return 0;
	return request_firmware(fw_out,sub,NULL);
}

static void tqftp_session_destroy(struct tqftp_session*s){
	if(!s)return;
	if(s->client)qrtr_client_close(s->client);
	skb_queue_purge(&s->rx);
	if(s->fw)release_firmware(s->fw);
	free(s->rw_buf);
	free(s);
}

static void tqftp_send_window(struct tqftp_session*s){
	uint32_t sent=0;
	uint8_t*pkt=malloc(4+s->blksize);
	if(!pkt)return;
	while(sent<s->wsize){
		size_t remain=s->offset<s->size?s->size-s->offset:0;
		size_t chunk=remain>s->blksize?s->blksize:remain;
		s->block++;
		put_be16(pkt,TFTP_OP_DATA);
		put_be16(pkt+2,s->block);
		if(chunk)memcpy(pkt+4,s->ro_data+s->offset,chunk);
		(void)qrtr_send(s->client,&s->peer,pkt,4+chunk);
		s->offset+=chunk;
		sent++;
		if(chunk<s->blksize){
			s->active=false;
			break;
		}
	}
	free(pkt);
}

static bool tqftp_session_process(struct tqftp_session*s){
	struct sk_buff*skb;
	bool done=false;
	while((skb=skb_dequeue(&s->rx))){
		if(skb->len>=4){
			uint16_t op=get_be16(skb->data);
			uint16_t blk=get_be16(skb->data+2);
			if(!s->write&&op==TFTP_OP_ACK){
				if(!s->active)done=true;
				else if(blk==s->block)tqftp_send_window(s);
			}else if(s->write&&op==TFTP_OP_DATA){
				size_t dlen=skb->len-4;
				if(blk==(uint16_t)(s->block+1U)){
					if(s->offset+dlen>TQFTP_MAX_RW_FILE_SIZE){
						tqftp_send_error(s->client,&s->peer,TFTP_ERR_DISK_FULL,"file too large");
						done=true;
					}else{
						if(s->offset+dlen>s->rw_cap){
							size_t ncap=MAX(s->rw_cap*2U,s->offset+dlen);
							uint8_t*nb=realloc(s->rw_buf,ncap);
							if(!nb){
								tqftp_send_error(s->client,&s->peer,TFTP_ERR_DISK_FULL,"oom");
								done=true;
								goto next_pkt;
							}
							s->rw_buf=nb;
							s->rw_cap=ncap;
						}
						if(dlen)memcpy(s->rw_buf+s->offset,skb->data+4,dlen);
						s->offset+=dlen;
						s->block=blk;
						tqftp_send_ack(s->client,&s->peer,blk);
						if(dlen<s->blksize){
							(void)tqftp_store_rw(s->path,s->rw_buf,s->offset);
							done=true;
						}
					}
				}
			}else if(op==TFTP_OP_ERROR){
				done=true;
			}
		}
next_pkt:
		kfree_skb(skb);
		if(done)break;
	}
	return done;
}

static void tqftp_session_rx(void*priv,const qrtr_address*source,const void*data,size_t len){
	struct tqftp_session*s=priv;
	struct sk_buff*skb;
	if(!source||source->node!=s->peer.node||source->port!=s->peer.port)return;
	if(!len||len>QRTR_MAX_PAYLOAD)return;
	s->deadline_ms=timer_read_milliseconds()+s->timeout_ms;
	skb=alloc_skb(len,GFP_KERNEL);
	if(!skb)return;
	memcpy(skb_put(skb,len),data,len);
	skb_queue_tail(&s->rx,skb);
	queue_work(tqftp_wq,&tqftp_rx_work);
}

static size_t tqftp_append_opt(uint8_t*buf,size_t pos,size_t cap,const char*k,const char*v){
	size_t kl=strlen(k)+1,vl=strlen(v)+1;
	if(pos+kl+vl>cap)return pos;
	memcpy(buf+pos,k,kl);pos+=kl;
	memcpy(buf+pos,v,vl);pos+=vl;
	return pos;
}

static void tqftp_handle_request(const qrtr_address*peer,const uint8_t*data,size_t len){
	struct tqftp_session*s=NULL;
	uint16_t op;
	const char*path,*mode;
	size_t pos=2;
	bool has_blksize=false,has_tsize=false,has_wsize=false,has_timeout=false;
	const char*timeout_opt="timeout";
	uint32_t blksize=TQFTP_DEFAULT_BLKSIZE,wsize=1,timeout=0;
	if(len<4)return;
	op=get_be16(data);
	if(op!=TFTP_OP_RRQ&&op!=TFTP_OP_WRQ)return;
	path=(const char*)(data+pos);
	const uint8_t*nul=memchr(data+pos,0,len-pos);
	if(!nul)return;
	pos=(size_t)(nul-data)+1;
	if(pos>=len)return;
	mode=(const char*)(data+pos);
	nul=memchr(data+pos,0,len-pos);
	if(!nul)return;
	pos=(size_t)(nul-data)+1;
	(void)mode;
	while(pos<len){
		const char*opt=(const char*)(data+pos);
		const char*val;
		nul=memchr(data+pos,0,len-pos);
		if(!nul)break;
		pos=(size_t)(nul-data)+1;
		if(pos>=len)break;
		val=(const char*)(data+pos);
		nul=memchr(data+pos,0,len-pos);
		if(!nul)break;
		pos=(size_t)(nul-data)+1;
		if(!strcasecmp(opt,"blksize")){
			unsigned long v=strtoul(val,NULL,10);
			if(v>=8&&v<=TQFTP_MAX_BLKSIZE){blksize=(uint32_t)v;has_blksize=true;}
		}else if(!strcasecmp(opt,"tsize")){
			has_tsize=true;
		}else if(!strcasecmp(opt,"wsize")){
			unsigned long v=strtoul(val,NULL,10);
			if(v>=1&&v<=16){wsize=(uint32_t)v;has_wsize=true;}
		}else if(!strcasecmp(opt,"timeout")||!strcasecmp(opt,"timeoutms")){
			timeout=(uint32_t)strtoul(val,NULL,10);
			timeout_opt=!strcasecmp(opt,"timeoutms")?"timeoutms":"timeout";
			has_timeout=true;
		}
	}
	log_debug("%s '%s' blksize=%u wsize=%u from %u:%u",
		op==TFTP_OP_RRQ?"RRQ":"WRQ",path,blksize,wsize,peer->node,peer->port);
	{
		unsigned sessions=0;
		for(struct tqftp_session*at=tqftp_sessions;at;at=at->next)sessions++;
		if(sessions>=TQFTP_MAX_SESSIONS){
			tqftp_send_error(tqftp_server_client,peer,TFTP_ERR_DISK_FULL,"too many sessions");
			return;
		}
	}
	s=zalloc(sizeof(*s));
	if(!s)return;
	s->active=true;
	s->write=(op==TFTP_OP_WRQ);
	s->peer=*peer;
	s->blksize=blksize;
	s->wsize=wsize;
	s->timeout_ms=(uint64_t)(timeout?MIN(timeout,60U):60U)*1000U;
	s->deadline_ms=timer_read_milliseconds()+s->timeout_ms;
	strlcpy(s->path,path,sizeof(s->path));
	skb_queue_head_init(&s->rx);
	if(qrtr_client_open(&s->client,tqftp_session_rx,s)){
		free(s);
		return;
	}
	if(!s->write){
		bool found_rw=false;
		mutex_lock_uninterruptible(&tqftp_lock);
		struct tqftp_rw_file*rw=tqftp_find_rw_locked(path);
		if(rw&&rw->size){
			s->rw_buf=malloc(rw->size);
			if(s->rw_buf){
				memcpy(s->rw_buf,rw->data,rw->size);
				s->ro_data=s->rw_buf;
				s->size=rw->size;
				found_rw=true;
			}
		}
		mutex_unlock(&tqftp_lock);
		if(!found_rw){
			if(tqftp_open_readonly(path,&s->fw)){
				tqftp_send_error(s->client,peer,TFTP_ERR_NOT_FOUND,"file not found");
				tqftp_session_destroy(s);
				return;
			}
			s->ro_data=s->fw->data;
			s->size=s->fw->size;
		}
	}
	if(has_blksize||has_tsize||has_wsize||has_timeout){
		uint8_t oack[256];
		char num[32];
		size_t opos=2;
		put_be16(oack,TFTP_OP_OACK);
		if(has_blksize){
			snprintf(num,sizeof(num),"%u",s->blksize);
			opos=tqftp_append_opt(oack,opos,sizeof(oack),"blksize",num);
		}
		if(has_tsize){
			snprintf(num,sizeof(num),"%zu",s->write?0:s->size);
			opos=tqftp_append_opt(oack,opos,sizeof(oack),"tsize",num);
		}
		if(has_wsize){
			snprintf(num,sizeof(num),"%u",s->wsize);
			opos=tqftp_append_opt(oack,opos,sizeof(oack),"wsize",num);
		}
		if(has_timeout){
			snprintf(num,sizeof(num),"%u",timeout?timeout:1);
			opos=tqftp_append_opt(oack,opos,sizeof(oack),timeout_opt,num);
		}
		(void)qrtr_send(s->client,peer,oack,opos);
	}else if(s->write){
		tqftp_send_ack(s->client,peer,0);
	}else{
		tqftp_send_window(s);
	}
	s->next=tqftp_sessions;
	tqftp_sessions=s;
	mod_delayed_work(tqftp_wq,&tqftp_timeout_work,1000);
}

static void tqftp_rx_dispatch(work_struct*work){
	struct sk_buff*skb;
	(void)work;
	while((skb=skb_dequeue(&tqftp_rx))){
		qrtr_address peer;
		memcpy(&peer,skb->cb,sizeof(peer));
		tqftp_handle_request(&peer,skb->data,skb->len);
		kfree_skb(skb);
	}
	for(struct tqftp_session**at=&tqftp_sessions;*at;){
		struct tqftp_session*s=*at;
		if(tqftp_session_process(s)){
			*at=s->next;
			tqftp_session_destroy(s);
		}else at=&s->next;
	}
	if(tqftp_sessions)mod_delayed_work(tqftp_wq,&tqftp_timeout_work,1000);
}

static void tqftp_server_rx(void*priv,const qrtr_address*source,const void*data,size_t len){
	struct sk_buff*skb;
	(void)priv;
	if(!len||len>QRTR_MAX_PAYLOAD)return;
	skb=alloc_skb(len,GFP_KERNEL);
	if(!skb)return;
	memcpy(skb_put(skb,len),data,len);
	memcpy(skb->cb,source,sizeof(*source));
	skb_queue_tail(&tqftp_rx,skb);
	queue_work(tqftp_wq,&tqftp_rx_work);
}

static void qcom_tqftp_init(void){
	int r;
	if(!qcom_pdm_platform_supported())return;
	skb_queue_head_init(&tqftp_rx);
	INIT_WORK(&tqftp_rx_work,tqftp_rx_dispatch);
	INIT_DELAYED_WORK(&tqftp_timeout_work,tqftp_timeout_dispatch);
	tqftp_wq=alloc_ordered_workqueue("qcom-tqftp",0);
	if(!tqftp_wq)return;
	if((r=qrtr_client_open(&tqftp_server_client,tqftp_server_rx,NULL))){
		log_warn("qrtr_client_open failed: %s",strerror(r));
		destroy_workqueue(tqftp_wq);
		tqftp_wq=NULL;
		return;
	}
	if((r=qrtr_server_publish(tqftp_server_client,TQFTP_SERVICE_ID,
		TQFTP_VERSION,TQFTP_INSTANCE))){
		log_warn("publish TFTP service failed: %s",strerror(r));
		qrtr_client_close(tqftp_server_client);
		tqftp_server_client=NULL;
		destroy_workqueue(tqftp_wq);
		tqftp_wq=NULL;
		return;
	}
	log_info("Qualcomm TFTP-over-QRTR service registered");
}

REGISTER_TASK_INIT(qcom_tqftp_init);
