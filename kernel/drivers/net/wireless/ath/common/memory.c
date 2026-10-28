/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"memory.h"

#define E(_type,_size,_tlv,_s,_f) \
	{_type,1,_size,NO_ARRAY,_tlv,offsetof(struct _s,_f),NULL}
#define U8(_tlv,_s,_f) E(QMI_UNSIGNED_1_BYTE,1,_tlv,_s,_f)
#define U32(_tlv,_s,_f) E(QMI_UNSIGNED_4_BYTE,4,_tlv,_s,_f)
#define U64(_tlv,_s,_f) E(QMI_UNSIGNED_8_BYTE,8,_tlv,_s,_f)
#define END {.data_type=QMI_EOTI}

struct mem_response{
	uint64_t addr;
	uint32_t size,type;
	uint8_t restore;
};

struct respond_mem{
	uint32_t n_seg;
	struct mem_response seg[ATH_WLFW_MAX_MEM];
};

static const qmi_elem_info mem_cfg_ei[]={
	U64(0,ath_wlfw_mem_cfg,offset),U32(0,ath_wlfw_mem_cfg,size),U8(0,ath_wlfw_mem_cfg,secure),END,
};

static const qmi_elem_info mem_seg_ei[]={
	U32(0,ath_wlfw_mem_seg,size),U32(0,ath_wlfw_mem_seg,type),E(QMI_DATA_LEN,1,0,ath_wlfw_mem_seg,n_cfg),
	{QMI_STRUCT,2,sizeof(struct ath_wlfw_mem_cfg),VAR_LEN_ARRAY,0,
	 offsetof(struct ath_wlfw_mem_seg,cfg),mem_cfg_ei},END,
};

const qmi_elem_info ath_wlfw_request_mem_ei[]={
	E(QMI_DATA_LEN,1,1,ath_wlfw_mem_request,n_seg),
	{QMI_STRUCT,ATH_WLFW_MAX_MEM,sizeof(struct ath_wlfw_mem_seg),VAR_LEN_ARRAY,1,
	 offsetof(struct ath_wlfw_mem_request,seg),mem_seg_ei},END,
};

static const qmi_elem_info mem_response_ei[]={
	U64(0,mem_response,addr),U32(0,mem_response,size),U32(0,mem_response,type),U8(0,mem_response,restore),END,
};

static const qmi_elem_info respond_mem_ei[]={
	E(QMI_DATA_LEN,1,1,respond_mem,n_seg),
	{QMI_STRUCT,ATH_WLFW_MAX_MEM,sizeof(struct mem_response),VAR_LEN_ARRAY,1,
	 offsetof(struct respond_mem,seg),mem_response_ei},END,
};

int ath_wlfw_mem_validate(const struct ath_wlfw_mem_request*req,size_t max_size){
	size_t total=0;
	if(!req||!req->n_seg||req->n_seg>ATH_WLFW_MAX_MEM)return EBADMSG;
	for(unsigned i=0;i<req->n_seg;i++){
		const struct ath_wlfw_mem_seg*s=&req->seg[i];
		if(!s->size||s->size>max_size||s->size>64U*1024*1024-total)return E2BIG;
		if(s->type!=1&&s->type!=2&&s->type!=3&&s->type!=4&&s->type!=9&&
			s->type!=ATH_WLFW_MEM_LPASS_SHARED)return ENOTSUP;
		if(s->n_cfg>ARRAY_SIZE(s->cfg))return EBADMSG;
		for(unsigned j=0;j<s->n_cfg;j++){
			const struct ath_wlfw_mem_cfg*c=&s->cfg[j];
			if(c->secure)return ENOTSUP;
			if(c->offset>s->size||c->size>s->size-c->offset)return EBADMSG;
		}
		total+=s->size;
	}
	return 0;
}

int ath_wlfw_mem_free(device*dev,struct ath_wlfw_mem_chunk*mem,size_t count,bool stopped){
	int r;
	if(!mem||!dev)return EINVAL;
	for(size_t i=0;i<count;i++)if(mem[i].vaddr&&!stopped)return EBUSY;
	for(size_t i=0;i<count;i++){
		struct ath_wlfw_mem_chunk*m=&mem[i];
		if(!m->vaddr)continue;
		if((r=dma_free_coherent_checked(dev,m->size,m->vaddr,m->paddr)))return r;
		*m=(struct ath_wlfw_mem_chunk){0};
	}
	return dma_cleanup_failed_coherent(dev);
}

int ath_wlfw_mem_respond_ops(device*dev,qmi_handle*handle,qmi_txn*txn,
	qmi_response_type_v01*resp,const struct ath_wlfw_mem_request*req,struct ath_wlfw_mem_chunk*mem,
	const struct ath_wlfw_mem_ops*ops){
	struct respond_mem*reply;
	int r,free_r=0;
	if(!dev||!mem||!ops||!ops->alloc||!ops->free||!ops->cleanup||!ops->send)return EINVAL;
	if((r=ath_wlfw_mem_validate(req,dma_max_coherent_size(dev))))return r;
	for(unsigned i=0;i<req->n_seg;i++)if(mem[i].vaddr)return EBUSY;
	if(!(reply=zalloc(sizeof(*reply))))return ENOMEM;
	reply->n_seg=req->n_seg;
	for(unsigned i=0;i<req->n_seg;i++){
		struct ath_wlfw_mem_chunk*m=&mem[i];
		m->size=req->seg[i].size,m->type=req->seg[i].type;
		if(!(m->vaddr=ops->alloc(dev,m->size,&m->paddr))){
			r=ENOMEM;
			goto rollback;
		}
		memset(m->vaddr,0,m->size);
		reply->seg[i]=(struct mem_response){.addr=m->paddr,.size=m->size,.type=m->type};
	}
	__sync_synchronize();
	r=ops->send(handle,txn,0x36,888,respond_mem_ei,reply,ath_wlfw_response_ei,resp);
	free(reply);
	return r;
rollback:
	for(unsigned i=0;i<req->n_seg;i++){
		struct ath_wlfw_mem_chunk*m=&mem[i];
		if(!m->vaddr)continue;
		if((free_r=ops->free(dev,m->size,m->vaddr,m->paddr)))break;
		*m=(struct ath_wlfw_mem_chunk){0};
	}
	if(!free_r)free_r=ops->cleanup(dev);
	free(reply);
	return free_r?free_r:r;
}

static void*ath_wlfw_mem_alloc(device*dev,size_t size,dma_addr_t*paddr){
	return dma_alloc_coherent(dev,size,paddr);
}

static int ath_wlfw_mem_free_one(device*dev,size_t size,void*vaddr,dma_addr_t paddr){
	return dma_free_coherent_checked(dev,size,vaddr,paddr);
}

static int ath_wlfw_mem_cleanup(device*dev){
	return dma_cleanup_failed_coherent(dev);
}

int ath_wlfw_mem_respond(device*dev,qmi_handle*handle,qmi_txn*txn,
	qmi_response_type_v01*resp,const struct ath_wlfw_mem_request*req,struct ath_wlfw_mem_chunk*mem){
	static const struct ath_wlfw_mem_ops ops={
		.alloc=ath_wlfw_mem_alloc,.free=ath_wlfw_mem_free_one,
		.cleanup=ath_wlfw_mem_cleanup,.send=ath_wlfw_send
	};
	return ath_wlfw_mem_respond_ops(dev,handle,txn,resp,req,mem,&ops);
}
