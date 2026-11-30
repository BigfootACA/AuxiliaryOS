/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah-rm"
#include"gunyah-private.h"
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define GH_RM_TIMEOUT_MS 1000U

void gh_rm_init(gh_rm*rm,const gh_rm_io*io,void*data){
	memzero(rm,sizeof(*rm));
	mutex_init(&rm->lock,"gunyah-rm");
	rm->io=io;
	rm->data=data;
	if(io){
		rm->source_tag=io->source_tag;
		rm->transport=io->transport;
		rm->capabilities=io->capabilities;
		rm->codec=&gh_rm_codec_common;
	}
	rm->self_vmid=UINT16_MAX;
	gh_rm_message_init(&rm->message,rm->payload,sizeof(rm->payload));
}

static int notify(gh_rm*rm){
	gh_rm_message*m=&rm->message;
	if(m->id==GH_RM_MEM_SHARED||m->id==GH_RM_MEM_ACCEPTED||m->id==GH_RM_MEM_RELEASED){
		gh_rm_note wire={0};
		int result=rm->codec&&rm->codec->decode_note?rm->codec->decode_note(m->id,m->data,m->size,&wire):ENOTSUP;
		gh_rm_memory_note note={.id=wire.id,.handle=wire.handle,.vmid=wire.vmid,.tag=wire.tag,.label=wire.label};
		if(result==ENOTSUP)result=gh_rm_memory_notification(m,&note);
		if(result){
			log_error("memory notification 0x%08x seq=%u bytes=%zu result=%d",m->id,m->sequence,m->size,result);
			return result;
		}
		log_debug("memory notification 0x%08x VM %u parcel=0x%x tag=0x%x",note.id,note.vmid,note.handle,note.tag);
		for(gh_rm_vm*vm=rm->vms;vm;vm=vm->next)
			if(vm->vmid==note.vmid&&vm->memory_changed)vm->memory_changed(vm,&note);
		return 0;
	}
	uint16_t vmid;
	unsigned status;
	int result=gh_rm_notification(&rm->message,&vmid,&status);
	if(result==ENOTSUP){
		rm->dropped++;
		log_debug("drop unknown notification 0x%08x seq=%u bytes=%zu",m->id,m->sequence,m->size);
		return 0;
	}
	if(result){
		log_error("VM notification 0x%08x seq=%u bytes=%zu result=%d",m->id,m->sequence,m->size,result);
		return result;
	}
	for(gh_rm_vm*vm=rm->vms;vm;vm=vm->next)if(vm->vmid==vmid){
		if(rm->message.id==GH_RM_VM_STATUS)log_debug("VM %u status=%u",vmid,status);
		else log_debug("VM %u exited type=%u reason-bytes=%u",vmid,gh_get_le16(m->data+2),gh_get_le32(m->data+4));
		if(vm->status==GH_VM_RESET_FAILED)continue;
		if(m->id==GH_RM_VM_EXITED&&vm->status>=GH_VM_RESETTING)continue;
		vm->status=status;
		if(vm->changed)vm->changed(vm);
	}
	return 0;
}

static bool rm_call_may_commit(uint32_t id)
{
	switch (id) {
	case GH_RM_GET_VMID:
	case GH_RM_VM_RESOURCES:
	case GH_RM_GET_LOG:
		return false;
	default:
		return true;
	}
}

static void abandon_reply(gh_rm*rm){
	gh_rm_message*m=&rm->message;
	if(m->active&&!m->complete){
		rm->ignoring=true;
		rm->ignore_sequence=m->sequence;
		rm->ignore_id=m->id;
		rm->ignore_fragments=m->continuations;
		rm->ignore_received=m->received;
	}
	gh_rm_message_init(m,rm->payload,sizeof(rm->payload));
}

static bool known_notification(uint32_t id){
	return id==GH_RM_VM_STATUS||id==GH_RM_VM_EXITED||id==GH_RM_MEM_SHARED||
		id==GH_RM_MEM_RELEASED||id==GH_RM_MEM_ACCEPTED;
}

/* Zero consumes a stale packet; one hands it to the active message decoder. */
static int route_packet(gh_rm*rm,const uint8_t*packet,size_t length,bool expected,uint16_t sequence,uint32_t id){
	if(length<GH_RM_HEADER_SIZE||length>GH_RM_PACKET_SIZE||packet[0]!=0x21)return EPROTO;
	unsigned type=packet[1]&3,count=packet[1]>>2;
	if(count>GH_RM_MAX_CONTINUATIONS)return EPROTO;
	uint16_t packet_sequence=gh_get_le16(packet+2);
	uint32_t packet_id=gh_get_le32(packet+4);
	if(type==3&&!known_notification(packet_id)){
		rm->dropped++;
		log_debug("drop unknown notification 0x%08x seq=%u fragments=%u",packet_id,packet_sequence,count);
		if(count){
			rm->note_ignoring=true;
			rm->note_sequence=packet_sequence;
			rm->note_id=packet_id;
			rm->note_fragments=count;
			rm->note_received=0;
		}
		return 0;
	}
	if(type==0&&rm->note_ignoring&&packet_sequence==rm->note_sequence&&packet_id==rm->note_id){
		if(length==GH_RM_HEADER_SIZE||count!=rm->note_fragments)return EPROTO;
		if(++rm->note_received==rm->note_fragments)rm->note_ignoring=false;
		return 0;
	}
	if(type==2){
		if(expected&&packet_sequence==sequence)return packet_id==id?1:EPROTO;
		if(expected&&packet_sequence>sequence)return EPROTO;
		rm->dropped++;
		rm->ignoring=count!=0;
		rm->ignore_sequence=packet_sequence;
		rm->ignore_id=packet_id;
		rm->ignore_fragments=count;
		rm->ignore_received=0;
		return 0;
	}
	if(type==0){
		if(!rm->ignoring)return 1;
		if(length==GH_RM_HEADER_SIZE||packet_sequence!=rm->ignore_sequence||
			packet_id!=rm->ignore_id||count!=rm->ignore_fragments)return EPROTO;
		rm->ignore_received++;
		if(rm->ignore_received==rm->ignore_fragments)rm->ignoring=false;
		return 0;
	}
	return type==3?1:EPROTO;
}

int gh_rm_poll(gh_rm*rm){
	if(!rm||rm->poisoned)return EIO;
	if(rm->message.complete)gh_rm_message_init(&rm->message,rm->payload,sizeof(rm->payload));
	uint8_t packet[GH_RM_PACKET_SIZE];
	for(unsigned packets=0;packets<256;packets++){
		size_t length=sizeof(packet);
		rm->rx_status=(gh_rm_io_status){0};
		int result=rm->io->recv(rm->data,packet,&length,&rm->rx_status);
		if(result==EAGAIN)return 0;
		if(!result)result=route_packet(rm,packet,length,false,0,0);
		if(result==1)result=gh_rm_decode(&rm->message,packet,length);
		else if(!result)continue;
		if(!result&&rm->message.type!=3)result=EPROTO;
		if(!result&&rm->message.complete){
			result=notify(rm);
			gh_rm_message_init(&rm->message,rm->payload,sizeof(rm->payload));
		}
		if(result){
			rm->poisoned=true;
			return result;
		}
	}
	return EAGAIN;
}

int gh_rm_call(gh_rm*rm,uint32_t id,const void*request,size_t size,void*reply,size_t capacity,size_t*received){
	if(received)*received=0;
	if(rm){rm->reply_error=0;rm->reply_error_valid=false;}
	if(!rm||!rm->io||!rm->io->send||!rm->io->recv||!rm->io->now||!rm->io->yield||
		(size&&!request)||(capacity&&!reply)||size>GH_RM_MAX_PAYLOAD)return EINVAL;
	if(rm->poisoned)return EIO;
	/* Never wrap into a sequence that could still have an old reply queued. */
	if(rm->sequence>UINT16_MAX)return EOVERFLOW;
	uint16_t sequence=rm->sequence++;
	rm->generation++;
	abandon_reply(rm);
	rm->pending=true;
	uint64_t start=rm->io->now(rm->data);
	uint8_t packet[GH_RM_PACKET_SIZE];
	size_t length;
	unsigned count=size?(size-1)/GH_RM_FRAGMENT_SIZE:0;
	int result;
	bool sent=false,ambiguous=false;
	for(unsigned fragment=0;fragment<=count;fragment++){
		result=gh_rm_encode(sequence,id,request,size,fragment,packet,&length);
		if(result)return result;
		for(;;){
			if(rm->io->now(rm->data)-start>=GH_RM_TIMEOUT_MS){
				result=ETIMEDOUT;
				ambiguous=sent;
				goto fail;
			}
			rm->tx_status=(gh_rm_io_status){0};
			result=rm->io->send(rm->data,packet,length,fragment==count,&rm->tx_status);
			if(result!=EAGAIN)break;
			result=gh_rm_poll(rm);
			if(result&&result!=EAGAIN)goto fail;
			rm->io->yield(rm->data);
		}
		if(result){ambiguous=sent||result==EPROTO;goto fail;}
		sent=true;
	}
	for(;;){
		if(rm->io->now(rm->data)-start>=GH_RM_TIMEOUT_MS){
			result=ETIMEDOUT;
			goto fail;
		}
		length=sizeof(packet);
		rm->rx_status=(gh_rm_io_status){0};
		result=rm->io->recv(rm->data,packet,&length,&rm->rx_status);
		if(result==EAGAIN){
			rm->io->yield(rm->data);
			continue;
		}
		if(result){ambiguous=true;goto fail;}
		result=route_packet(rm,packet,length,true,sequence,id);
		if(result<0){ambiguous=true;goto fail;}
		if(result==1&&(packet[1]&3)==2&&length>=12){
			rm->reply_error=gh_get_le32(packet+8);
			rm->reply_error_valid=true;
		}
		if(result==1)result=gh_rm_decode(&rm->message,packet,length);
		else if(!result)continue;
		if(result){ambiguous=true;goto fail;}
		gh_rm_message*m=&rm->message;
		if(!m->complete)continue;
		if(m->type==3){
			result=notify(rm);
			if(result)goto fail;
			gh_rm_message_init(m,rm->payload,sizeof(rm->payload));
			continue;
		}
		result=gh_rm_error(m->error);
		if(result){
			if (m->size) {
				result = EPROTO;
				ambiguous = rm_call_may_commit(id);
				goto fail;
			}
			if (result == EBADMSG) {
				result = EPROTO;
				ambiguous = rm_call_may_commit(id);
				goto fail;
			}
			goto done;
		}
		if(received)*received=m->size;
		if(m->size>capacity){
			result=EMSGSIZE;
			/* A successful RM operation may have committed before its
			 * reply exceeded the caller's buffer. */
			ambiguous=true;
			goto fail;
		}
		if(m->size)memcpy(reply,m->data,m->size);
		result=0;
		goto done;
	}
fail:
	/* A fully sent request has a unique sequence until exhaustion, so a late
	 * reply is discarded without preventing a later transaction. */
	if(ambiguous)rm->poisoned=true;
	if(rm->message.active)abandon_reply(rm);
done:
	rm->pending=false;
	if(result)log_error("RPC 0x%08x seq=%u result=%d RM error valid=%u raw=0x%x",
		id,(unsigned)sequence,result,rm->reply_error_valid,rm->reply_error);
	return result;
}

int gh_rm_query_vmid(gh_rm*rm,uint16_t*vmid){
	if(!rm||!vmid)return EINVAL;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	uint8_t reply[4]={0};
	size_t length;
	result=gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length);
	if(!result){
		if(length!=sizeof(reply)){
			rm->poisoned=true;
			result=EPROTO;
		}else{
			uint16_t self=gh_get_le16(reply);
			if(gh_get_le16(reply+2)||!self||self==UINT16_MAX||
				(rm->self_vmid!=UINT16_MAX&&self!=rm->self_vmid)){
				rm->poisoned=true;
				result=EPROTO;
			}else *vmid=rm->self_vmid=self;
		}
	}
	mutex_unlock(&rm->lock);
	return result;
}

int gh_rm_query_resources(gh_rm*rm,gh_rm_resource**resources,unsigned*count){
	if(!rm||!resources||!count)return EINVAL;
	*resources=NULL;
	*count=0;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	uint8_t*reply=NULL;
	gh_rm_resource*items=NULL;
	if(rm->self_vmid==UINT16_MAX){result=ENODEV;goto done;}
	reply=malloc(GH_RM_MAX_PAYLOAD);
	if(!reply){result=ENOMEM;goto done;}
	uint8_t request[4]={0};
	gh_put_le16(request,rm->self_vmid);
	size_t length;
	result=gh_rm_call(rm,GH_RM_VM_RESOURCES,request,sizeof(request),reply,GH_RM_MAX_PAYLOAD,&length);
	if(result)goto done;
	unsigned n=0;
	const gh_rm_codec*codec=rm->codec?:&gh_rm_codec_common;
	items=calloc((GH_RM_MAX_PAYLOAD-4)/44,sizeof(*items));
	if(!items){result=ENOMEM;goto done;}
	result=codec->decode_resources(reply,length,items,(GH_RM_MAX_PAYLOAD-4)/44,&n);
	if(result){rm->poisoned=true;goto done;}
	*resources=items;
	*count=n;
	items=NULL;
done:
	free(items);
	free(reply);
	mutex_unlock(&rm->lock);
	return result;
}

int gh_rm_vm_alloc(gh_rm*rm,gh_rm_vm*vm){
	if(!rm||!vm||vm->allocated||vm->uncertain)return EINVAL;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	if(rm->self_vmid==UINT16_MAX){
		mutex_unlock(&rm->lock);
		return ENODEV;
	}
	uint8_t request[4]={0},reply[4]={0};
	size_t length;
	result=gh_rm_call(rm,GH_RM_VM_ALLOC,request,sizeof(request),reply,sizeof(reply),&length);
	if(result==ETIMEDOUT)rm->poisoned=true;
	if(!result){
		uint16_t vmid=gh_get_le16(reply);
		if(length!=sizeof(reply)||!vmid||vmid==UINT16_MAX||vmid==0xff||
			vmid==rm->self_vmid||gh_get_le16(reply+2))result=EPROTO;
		else if(rm->io->vmid_reserved&&rm->io->vmid_reserved(rm->data,vmid))result=EPROTO;
		else{
			for(gh_rm_vm*other=rm->vms;other;other=other->next)if(other->vmid==vmid)result=EPROTO;
		}
		if(!result){
			*vm=(gh_rm_vm){.rm=rm,.vmid=vmid,.allocated=true,.next=rm->vms};
			rm->vms=vm;
			log_info("new guest VMID %u allocated",vmid);
		}else rm->poisoned=true;
	}
	if(rm->poisoned)vm->uncertain=true;
	mutex_unlock(&rm->lock);
	return result;
}

int gh_rm_vm_dealloc(gh_rm_vm*vm){
	if(!vm||!vm->allocated||!vm->rm)return EINVAL;
	gh_rm*rm=vm->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	/* An unstarted allocation or a confirmed reset may be deallocated. */
	if(rm->self_vmid==UINT16_MAX)result=ENODEV;
	else if(vm->vmid==rm->self_vmid||!vm->vmid||vm->vmid==0xff||vm->vmid==UINT16_MAX)result=EPERM;
	else if (vm->uncertain ||
		(vm->status > 1 && vm->status != 5 && vm->status != 11))
		result = EBUSY;
	else{
		uint8_t request[4]={0};
		gh_put_le16(request,vm->vmid);
		result=gh_rm_call(rm,GH_RM_VM_DEALLOC,request,sizeof(request),NULL,0,NULL);
		if(!result){
			gh_rm_vm**link=&rm->vms;
			while(*link&&*link!=vm)link=&(*link)->next;
			if(*link)*link=vm->next;
			memzero(vm,sizeof(*vm));
		}else if(rm->poisoned)vm->uncertain=true;
	}
	mutex_unlock(&rm->lock);
	return result;
}
