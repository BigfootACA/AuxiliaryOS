/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"pci.h"
#include"packet.h"

enum{FREE,RESERVED,POSTED};

int ath12k_packets_free(struct ath12k_packets**owner,bool dma_stopped){
	struct ath12k_packets*pool;
	device*dev;
	int r;
	if(!owner)return EINVAL;
	if(!(pool=*owner))return 0;
	if(pool->published&&!dma_stopped)return EBUSY;
	pool->retiring=true;
	dev=pci_dma_device(pool->ar->pdev);
	if(pool->banks)for(unsigned i=0;i<pool->num_banks;i++)
		if((r=ath12k_dma_free(dev,&pool->banks[i])))return r;
	if((r=dma_cleanup_failed_coherent(dev)))return r;
	free(pool->banks),free(pool->packet),free(pool);
	*owner=NULL;
	return 0;
}

int ath12k_packets_alloc(struct ath12k_pci*ar,unsigned count,unsigned bytes,
	struct ath12k_packets**owner){
	struct ath12k_packets*pool;
	device*dev;
	size_t entries;
	int r,cleanup;
	if(!ar||!ar->pdev||!owner||count<2||count>16384||(count&(count-1))||
		!bytes||bytes>65535)return EINVAL;
	if(*owner)return EBUSY;
	pool=zalloc(sizeof(*pool));
	if(!pool)return ENOMEM;
	*owner=pool,pool->ar=ar,pool->count=count,pool->bytes=bytes;
	pool->stride=(bytes+127)&~127U;
	for(unsigned n=count;n>1;n>>=1)pool->index_bits++;
	dev=pci_dma_device(ar->pdev);
	entries=dma_max_coherent_size(dev)/pool->stride;
	if(!entries){r=E2BIG;goto fail;}
	pool->bank_entries=MIN(entries,(size_t)count);
	pool->num_banks=(count+pool->bank_entries-1)/pool->bank_entries;
	pool->banks=zalloc(pool->num_banks*sizeof(*pool->banks));
	pool->packet=zalloc(count*sizeof(*pool->packet));
	if(!pool->banks||!pool->packet){r=ENOMEM;goto fail;}
	for(unsigned i=0,left=count;i<pool->num_banks;i++){
		struct ath12k_dma_buf*bank=&pool->banks[i];
		unsigned n=MIN(left,pool->bank_entries);
		if((r=ath12k_dma_alloc(dev,bank,(size_t)n*pool->stride)))goto fail;
		if((bank->dma>>40)||(bank->dma&127)||((uintptr_t)bank->cpu&127)||
			bank->size-1>((1ULL<<40)-1)-bank->dma){r=ERANGE;goto fail;}
		left-=n;
	}
	for(unsigned i=0;i<count;i++){
		struct ath12k_dma_buf*bank=&pool->banks[i/pool->bank_entries];
		unsigned offset=i%pool->bank_entries*pool->stride;
		pool->packet[i]=(struct ath12k_packet){.cpu=bank->cpu+offset,.dma=bank->dma+offset};
	}
	pool->ready=true;
	return 0;
fail:
	cleanup=ath12k_packets_free(owner,false);
	return cleanup?:r;
}

static struct ath12k_packet*find(struct ath12k_packets*pool,unsigned cookie){
	unsigned index;
	if(!pool||!pool->ready||pool->retiring||!cookie||cookie>0xfffff)return NULL;
	index=cookie&((1U<<pool->index_bits)-1);
	if(index>=pool->count||pool->packet[index].cookie!=cookie)return NULL;
	return &pool->packet[index];
}

int ath12k_packet_reserve(struct ath12k_packets*pool,struct ath12k_packet**packet){
	if(!pool||!packet)return EINVAL;
	*packet=NULL;
	if(!pool->ready||pool->retiring)return ENOTCONN;
	for(unsigned n=0;n<pool->count;n++){
		unsigned index=(pool->next+n)%pool->count;
		struct ath12k_packet*p=&pool->packet[index];
		unsigned generation;
		if(p->state!=FREE)continue;
		generation=((p->cookie>>pool->index_bits)+1)&(0xfffffU>>pool->index_bits);
		if(!generation)generation=1;
		p->cookie=(generation<<pool->index_bits)|index,p->state=RESERVED;
		memset(p->cpu,0,pool->bytes);
		pool->next=(index+1)%pool->count;
		*packet=p;
		return 0;
	}
	return ENOSPC;
}

int ath12k_packet_cancel(struct ath12k_packets*pool,unsigned cookie){
	struct ath12k_packet*p=find(pool,cookie);
	if(!p||p->state!=RESERVED)return EBADMSG;
	p->state=FREE;
	return 0;
}

int ath12k_packet_publish(struct ath12k_packets*pool,unsigned cookie){
	struct ath12k_packet*p=find(pool,cookie);
	if(!p||p->state!=RESERVED)return EBADMSG;
	p->state=POSTED,pool->published=true;
	return 0;
}

int ath12k_packet_unpublish(struct ath12k_packets*pool,unsigned cookie){
	struct ath12k_packet*p=find(pool,cookie);
	if(!p||p->state!=POSTED)return EBADMSG;
	p->state=FREE;
	return 0;
}

int ath12k_packet_lookup(struct ath12k_packets*pool,unsigned cookie,dma_addr_t address,
	struct ath12k_packet**packet){
	struct ath12k_packet*p;
	if(!packet)return EINVAL;
	*packet=NULL;
	p=find(pool,cookie);
	if(!p||p->state!=POSTED||p->dma!=address)return EBADMSG;
	*packet=p;
	return 0;
}

int ath12k_packet_complete(struct ath12k_packets*pool,unsigned cookie,dma_addr_t address){
	struct ath12k_packet*p;
	int r=ath12k_packet_lookup(pool,cookie,address,&p);
	if(r)return r;
	p->state=FREE;
	return 0;
}
