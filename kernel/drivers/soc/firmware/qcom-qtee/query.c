/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-qtee"
#include"qcom-qtee.h"
#include"qcom-qtee-ram.h"
#include"qcom-qtee-rpmb.h"
#include"keymint.h"
#include"../qcom-scm/scm-state.h"
#include<kernel/core/cmdline.h>
#include<stdlib.h>
#include<kernel/crypt/crypto.h>
#include<kernel/storage/ufs-readonly.h>

typedef struct qcom_qtee_native{
	qcom_scm_state*scm;
	qcom_qtee_session session;
	qcom_qtee_rpmb rpmb;
	qcom_keymint_input keymint;
	qcom_keymint_metadata metadata;
}qcom_qtee_native;

static char query[24];
REGISTER_CMDLINE(qcom_qtee_query){
	.key="qcom_qtee.query=",
	.type=cmd_cb_str,
	.target.ptr=query,
	.val_len=sizeof(query),
};

static int native_alloc_size(void*data,size_t size,qcom_qtee_buffer*buffer){
	qcom_qtee_native*native=data;
	const char*phase=buffer==&native->session.in?"in-alloc":"out-alloc";
	const char*step="dma-range";
	int r;
	if(native->scm->convention!=QCOM_SCM_CONVENTION_ARM_32&&native->scm->convention!=QCOM_SCM_CONVENTION_ARM_64)return ENOTSUP;
	*buffer=(qcom_qtee_buffer){.size=round_up(size,PAGE_SIZE)};
	buffer->data=dma_alloc_coherent(native->scm->dev,buffer->size,&buffer->address);
	if(!buffer->data){
		r=errno?:ENOMEM;
		log_error("phase=%s dma_r=%d",phase,r);
		return r;
	}
	memset(buffer->data,0,buffer->size);
	if((buffer->address&(PAGE_SIZE-1U))||buffer->address>UINT64_MAX-(buffer->size-1U))r=ERANGE;
	else if(native->scm->convention!=QCOM_SCM_CONVENTION_ARM_64&&
		buffer->address>UINT32_MAX-(buffer->size-1U))r=ERANGE;
	else{
		step="bridge";
		r=qcom_scm_shm_bridge_create_region(buffer->address,buffer->size,&buffer->bridge);
	}
	log_debug("phase=%s step=%s r=%d bridge_enabled=%u bytes=%zu",phase,step,r,native->scm->shm_bridge_enabled,buffer->size);
	if(r){
		dma_free_coherent(native->scm->dev,buffer->size,buffer->data,buffer->address);
		*buffer=(qcom_qtee_buffer){0};
		return r;
	}
	buffer->shared=native->scm->shm_bridge_enabled;
	return 0;
}

static int native_alloc(void*data,qcom_qtee_buffer*buffer){
	return native_alloc_size(data,QCOM_QTEE_BUFFER_SIZE,buffer);
}

static int native_free(void*data,qcom_qtee_buffer*buffer){
	qcom_qtee_native*native=data;
	int r;
	if(buffer->shared){
		r=qcom_scm_shm_bridge_delete(buffer->bridge);
		log_debug("phase=%s unshare_r=%d",buffer==&native->session.in?"in-free":"out-free",r);
		if(r)return r;
	}
	crypto_memzero(buffer->data,buffer->size);
	dma_free_coherent(native->scm->dev,buffer->size,buffer->data,buffer->address);
	*buffer=(qcom_qtee_buffer){0};
	return 0;
}

static void native_sync(void*data,qcom_qtee_buffer*buffer,bool device){
	qcom_qtee_native*native=data;
	if(device)dma_sync_single_for_device(native->scm->dev,buffer->address,buffer->size,DMA_BIDIRECTIONAL);
	else dma_sync_single_for_cpu(native->scm->dev,buffer->address,buffer->size,DMA_BIDIRECTIONAL);
}

static int native_call(void*data,const qcom_scm_desc*desc,qcom_scm_res*result){
	qcom_qtee_native*native=data;
	qcom_qtee_session*s=&native->session;
	int r;
	dma_sync_single_for_device(native->scm->dev,s->in.address,s->in.size,DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(native->scm->dev,s->out.address,s->out.size,DMA_BIDIRECTIONAL);
	if(s->pool&&(r=qcom_qtee_pool_sync(s->pool,native_sync,data,true))!=0)return r;
	r=qcom_scm_call_state(native->scm,desc,result,false,true);
	dma_sync_single_for_cpu(native->scm->dev,s->in.address,s->in.size,DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(native->scm->dev,s->out.address,s->out.size,DMA_BIDIRECTIONAL);
	if(s->pool){int sync=qcom_qtee_pool_sync(s->pool,native_sync,data,false);if(!r)r=sync;}
	log_debug("phase=%s owner=%u svc=%u cmd=%u scm_r=%d reply_valid=%u ret0=%#llx ret1=%#llx ret2=%#llx",
		s->phase?:"unknown",desc->owner,desc->svc,desc->cmd,r,!r,
		(unsigned long long)result->result[0],(unsigned long long)result->result[1],(unsigned long long)result->result[2]);
	return r;
}

static const qcom_qtee_ops native_ops={.alloc=native_alloc,.free=native_free,.call=native_call};
static const qcom_qtee_ram_ops ram_ops={.alloc=native_alloc_size,.free=native_free};

bool qcom_qtee_is_app_query(const char*query){
	return query&&(!strcmp(query,"keymint-ro-open")||!strcmp(query,"keymint-ro-chars")||
		!strcmp(query,"keymint-ro-decrypt")||!strcmp(query,"keymint-ro-convert")||
		!strcmp(query,"keymint-ro-metadata"));
}

bool qcom_qtee_app_query_ready(const char*query,struct gendisk*disk){
	return qcom_qtee_is_app_query(query)&&disk&&qcom_ufs_readonly_ready(disk);
}

static void qcom_qtee_query_init(void){
	qcom_qtee_native*native;
	uint32_t qtee_version,app_id;
	bool metadata=!strcmp(query,"keymint-ro-metadata");
	bool convert=metadata||!strcmp(query,"keymint-ro-convert");
	bool decrypt=convert||!strcmp(query,"keymint-ro-decrypt");
	bool app_query=qcom_qtee_is_app_query(query);
	char volatile_keymint[3];
	int r,cleanup;
	if(!query[0])return;
	if(strcmp(query,"qtee")&&strcmp(query,"keymint-lookup")&&strcmp(query,"transport")&&!app_query){
		log_error("unknown query mode; no TEE call issued");
		return;
	}
	if(app_query&&(!cmdline_get_value(volatile_keymint,sizeof(volatile_keymint),
		"qcom_qtee.volatile_keymint")||strcmp(volatile_keymint,"1"))){
		log_error("volatile KeyMint firmware not confirmed; no TEE call issued");
		return;
	}
	native=zalloc(sizeof(*native));
	if(!native){log_error("query allocation failed");return;}
	if(app_query){
		native->metadata.disk=blk_disk_get_by_partlabel("userdata");
		if(!qcom_qtee_app_query_ready(query,native->metadata.disk)){
			log_error("app-query firewall not ready; no TEE call issued");
			if(native->metadata.disk)blk_disk_put(native->metadata.disk);
			free(native);return;
		}
	}
	r=app_query?qcom_keymint_read_input(&native->keymint,decrypt,!metadata):0;
	if(r){
		log_error("metadata input stopped: %s; no TEE query issued",strerror(r));
		crypto_memzero(&native->keymint,sizeof(native->keymint));
		if(native->metadata.disk)blk_disk_put(native->metadata.disk);
		free(native);
		return;
	}
	native->keymint.convert=convert;
	if(metadata){native->keymint.metadata=qcom_keymint_metadata_probe;native->keymint.metadata_data=&native->metadata;}
	native->scm=qcom_scm_state_acquire(true);
	if(!native->scm){
		crypto_memzero(&native->keymint,sizeof(native->keymint));
		if(native->metadata.disk)blk_disk_put(native->metadata.disk);
		free(native);log_error("SCM is unavailable");return;
	}
	log_debug("mode=%s identity=kernel qtee_root_credentials=null convention=%u bridge_enabled=%u vmid=%u",
		query,native->scm->convention,native->scm->shm_bridge_enabled,native->scm->shm_bridge_vmid);
	r=qcom_qtee_session_open(&native->session,&native_ops,native);
	if(r)goto out;
	if (metadata) {
		r = qcom_qtee_metadata_query(&native->session, &native->keymint);
		goto out;
	}
	if(app_query){
		native->rpmb.device=rpmb_device_get();
		if(!native->rpmb.device){r=errno?:ENODEV;goto out;}
		r=qcom_qtee_rpmb_init(&native->rpmb,native->rpmb.device);
		if(r)goto out;
		r=qcom_qtee_pool_create(&native->session.pool,&ram_ops,native);
		if(!r)r=qcom_qtee_readonly_app_query(&native->session,&native->rpmb,&native->keymint);
		goto out;
	}
	if(strcmp(query,"keymint-lookup")){
		r=qcom_qtee_version_query(&native->session,&qtee_version);
		if(!r)log_info("QTEE version %u.%u.%u",(qtee_version>>22)&255U,(qtee_version>>12)&255U,qtee_version&4095U);
		else log_error("version query stopped: %s",strerror(r));
	}
	if(strcmp(query,"qtee")&&!native->session.poisoned){
		log_debug("lookup name=%s bytes=%zu image_source=none",QCOM_QTEE_KEYMINT_NAME,sizeof(QCOM_QTEE_KEYMINT_NAME)-1U);
		r=qcom_qtee_keymint_lookup(&native->session,&app_id);
		if(!r)log_debug("loaded keymint TA id=%u; no TA command issued",app_id);
		else if(r==ENOENT)log_warn("keymint TA is not loaded; stopping");
	}
out:
	crypto_memzero(&native->keymint,sizeof(native->keymint));
	if(r)log_error("query stopped: %s",strerror(r));
	cleanup=qcom_qtee_session_close(&native->session);
	if(cleanup)log_error("shared-memory cleanup stopped: %s",strerror(cleanup));
	if(native->rpmb.device){rpmb_device_put(native->rpmb.device);native->rpmb.device=NULL;}
	if(native->session.pool){
		cleanup=qcom_qtee_pool_destroy(native->session.pool);
		if(cleanup){log_error("retaining owned objects: %s; no more TEE calls",strerror(cleanup));return;}
		native->session.pool=NULL;
	}
	if(native->session.in.data||native->session.out.data){
		/* QTEE may still own a suspended invocation or a shared region. */
		log_error("retaining query context; do not continue with TEE calls or firmware handoff");
		return;
	}
	qcom_scm_state_release(native->scm);
	if(native->metadata.disk&&!native->metadata.retained)blk_disk_put(native->metadata.disk);
	free(native);
}

REGISTER_PROBE_INIT(qcom_qtee_query_init);
