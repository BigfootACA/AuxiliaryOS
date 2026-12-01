/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include"transport-internal.h"

int ath12k_ce_free(struct ath12k_transport*t,bool dma_stopped){
	device*dev=pci_dma_device(t->ar->pdev);
	int r;
	if(t->published&&!dma_stopped)return EBUSY;
	for(unsigned i=0;i<t->config->num_host;i++){
		struct ath12k_ce_pipe*p=&t->pipes[i];
		const struct ath12k_ce_host*h=&t->config->host[i];
		if(p->txbuf)for(unsigned j=0;j<h->source;j++)
			if((r=ath12k_dma_free(dev,&p->txbuf[j])))return r;
		if(p->rxbuf)for(unsigned j=0;j<h->destination;j++)
			if((r=ath12k_dma_free(dev,&p->rxbuf[j])))return r;
		if((r=ath12k_ring_free(&p->tx,dma_stopped)))return r;
		if((r=ath12k_ring_free(&p->rx,dma_stopped)))return r;
		if((r=ath12k_ring_free(&p->status,dma_stopped)))return r;
		free(p->txbuf),p->txbuf=NULL;
		free(p->rxbuf),p->rxbuf=NULL;
	}
	if((r=dma_cleanup_failed_coherent(dev)))return r;
	t->published=false;
	return 0;
}

int ath12k_ce_alloc(struct ath12k_transport*t){
	device*dev=pci_dma_device(t->ar->pdev);
	const struct ath12k_ce_config*c=t->config;
	int r;
	if(!c||!c->host||!c->num_host||c->num_host>ATH12K_CE_MAX)return EINVAL;
	for(unsigned i=0;i<c->num_host;i++){
		struct ath12k_ce_pipe*p=&t->pipes[i];
		const struct ath12k_ce_host*h=&c->host[i];
		struct ath12k_ring_layout layout={.max_words=0xffff,.words=4,.id=64+i,
			.config=c->source_base+i*c->stride,.doorbell=c->source_base+i*c->stride+0x400};
		if(h->source){
			if(h->bytes<8||h->bytes>UINT16_MAX)return EINVAL;
			p->txbuf=zalloc(h->source*sizeof(*p->txbuf));
			if(!p->txbuf)return ENOMEM;
			if((r=ath12k_ring_alloc(t->ar,&p->tx,&layout,h->source)))return r;
		}
		if(h->destination){
			if(!h->bytes||h->bytes>UINT16_MAX)return EINVAL;
			p->rxbuf=zalloc(h->destination*sizeof(*p->rxbuf));
			if(!p->rxbuf)return ENOMEM;
			layout.config=c->destination_base+i*c->stride,layout.doorbell=layout.config+0x400;
			layout.id=81+i,layout.words=2;
			if((r=ath12k_ring_alloc(t->ar,&p->rx,&layout,h->destination)))return r;
			layout.config+=0x58,layout.doorbell+=0x0c,layout.id=100+i,layout.words=4;
			layout.destination=true;
			if((r=ath12k_ring_alloc(t->ar,&p->status,&layout,h->destination)))return r;
			for(unsigned j=0;j<h->destination;j++){
				if((r=ath12k_dma_alloc(dev,&p->rxbuf[j],h->bytes)))return r;
				if(p->rxbuf[j].dma>>40)return ERANGE;
			}
		}
	}
	return 0;
}

static int refill(struct ath12k_ce_pipe*p){
	uint32_t*desc;
	unsigned index;
	int r;
	for(unsigned n=0;n<p->rx.count;n++){
		r=ath12k_ring_get(&p->rx,(void**)&desc,&index);
		if(r==EAGAIN)return 0;
		if(r)return r;
		desc[0]=htole32(p->rxbuf[index].dma);
		desc[1]=htole32(p->rxbuf[index].dma>>32);
		if((r=ath12k_ring_advance(&p->rx)))return r;
	}
	return 0;
}

int ath12k_ce_start(struct ath12k_transport*t){
	unsigned msi_index=0;
	int r;
	for(unsigned i=0;i<t->config->num_host;i++){
		struct ath12k_ce_pipe*p=&t->pipes[i];
		const struct ath12k_ce_host*h=&t->config->host[i];
		bool irq=!(h->flags&8);
		unsigned message=t->msi_data+t->msi_base+msi_index%t->msi_count;
		uint64_t address=irq?t->msi:0;
		if(irq)msi_index++;
		if(h->source){
			t->published=true;
			if((r=ath12k_ring_program(&p->tx,address,message)))return r;
		}
		if(h->destination){
			uint32_t offset=t->config->destination_base+i*t->config->stride+0xb0,value;
			t->published=true;
			if((r=ath12k_ring_program(&p->rx,0,0)))return r;
			if((r=ath12k_ring_program(&p->status,address,message)))return r;
			if((r=ath12k_pci_read32(t->ar,offset,&value)))return r;
			if((r=ath12k_pci_write32(t->ar,offset,(value&~0xffffU)|h->bytes)))return r;
			if((r=refill(p)))return r;
		}
	}
	return 0;
}

int ath12k_ce_send(struct ath12k_transport*t,unsigned pipe,unsigned endpoint,
	const uint32_t header[2],const void*data,size_t length){
	struct ath12k_dma_buf*buf;
	uint32_t*desc;
	unsigned index;
	int r;
	if(pipe>=t->config->num_host||!t->running||t->failed)return ENOTCONN;
	const struct ath12k_ce_host*h=&t->config->host[pipe];
	struct ath12k_ce_pipe*p=&t->pipes[pipe];
	if(!h->source||h->bytes<8||length>h->bytes-8)return EMSGSIZE;
	if((r=ath12k_ring_get(&p->tx,(void**)&desc,&index)))return r;
	buf=&p->txbuf[index];
	if(buf->cpu)return EBUSY;
	if((r=ath12k_dma_alloc(pci_dma_device(t->ar->pdev),buf,length+8)))return r;
	if(buf->dma>>40){
		r=ath12k_dma_free(pci_dma_device(t->ar->pdev),buf);
		return r?:ERANGE;
	}
	memcpy(buf->cpu,header,8),memcpy(buf->cpu+8,data,length);
	desc[0]=htole32(buf->dma),desc[1]=htole32((buf->dma>>32)|((length+8)<<16));
	desc[2]=htole32(endpoint),desc[3]=0;
	r=ath12k_ring_advance(&p->tx);
	if(r)t->failed=true;
	else p->submitted++;
	return r;
}

int ath12k_ce_poll(struct ath12k_transport*t){
	int r;
	for(unsigned i=0;i<t->config->num_host;i++){
		struct ath12k_ce_pipe*p=&t->pipes[i];
		if(p->tx.ready)for(unsigned n=0;n<64;n++){
			unsigned index;
			r=ath12k_ring_reap(&p->tx,&index);
			if(r==EAGAIN)break;
			if(r)return r;
			if(!p->txbuf[index].cpu)return EPROTO;
			if((r=ath12k_dma_free(pci_dma_device(t->ar->pdev),&p->txbuf[index])))return r;
			p->completed++;
		}
		if(!p->status.ready)continue;
		for(unsigned n=0;n<64;n++){
			uint32_t*desc;
			unsigned status_index,index,bytes;
			r=ath12k_ring_get(&p->status,(void**)&desc,&status_index);
			if(r==EAGAIN)break;
			if(r)return r;
			bytes=le32toh(desc[0])>>16;
			r=ath12k_ring_reap(&p->rx,&index);
			bool diagnostic=t->diagnostic&&t->raw_ce<64;
			if(diagnostic){
				t->raw_ce++;
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k raw CE %u: status index %u desc %08x/%08x/%08x/%08x reap %d",
					i,status_index,le32toh(desc[0]),le32toh(desc[1]),le32toh(desc[2]),le32toh(desc[3]),r);
				dev_debug(pci_dma_device(t->ar->pdev),"ath12k raw CE %u: RX posted %u reaped %u consumed %u status %u produced %u cookie %x",
					i,p->rx.position,p->rx.reaped,le32toh(__atomic_load_n((uint32_t*)p->rx.remote.cpu,__ATOMIC_ACQUIRE)),
					p->status.position,le32toh(__atomic_load_n((uint32_t*)p->status.remote.cpu,__ATOMIC_ACQUIRE)),t->probe_cookie);
			}
			if(r==EAGAIN){p->status.incomplete++;break;}
			if(r)return r;
			if(!bytes||bytes>p->rxbuf[index].size)return EBADMSG;
			r=ath12k_htc_receive(t,p->rxbuf[index].cpu,bytes);
			if(diagnostic)dev_debug(pci_dma_device(t->ar->pdev),"ath12k raw CE %u: buffer %u length %u dispatch %d pending %u cookie %x",
				i,index,bytes,r,t->command_pending,t->probe_cookie);
			if(r)return r;
			desc[0]&=htole32(0xffff);
			if((r=ath12k_ring_advance(&p->status)))return r;
			if((r=refill(p)))return r;
		}
	}
	return 0;
}
