/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* VirtIO crypto AES provider, based on Linux drivers/crypto/virtio. */

#define TAG "virtio-crypto"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/crypt/crypto.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include<platform.h>
#include "virtio-crypto-protocol.h"

#define VIRTIO_ID_CRYPTO 20U
#define VIRTIO_CRYPTO_QUEUE_MIN 5U
#define VIRTIO_CRYPTO_CTRL_QUEUE_MIN 3U
#define VIRTIO_CRYPTO_WAIT_POLL_MS 1000U

typedef struct virtio_crypto{
	virtio_device*vdev;
	virtio_queue*dataq;
	virtio_queue*ctrlq;
	completion data_done;
	completion ctrl_done;
	crypto_provider provider;
	uint32_t crypto_services;
	uint32_t cipher_algo_l;
	uint32_t cipher_algo_h;
	uint32_t max_cipher_key_len;
	uint64_t max_size;
	uint32_t max_dataqueues;
	bool provider_registered;
	bool hw_ready;
}virtio_crypto;

static uint32_t vc_cipher_bit(crypto_algorithm algorithm){
	switch(algorithm){
		case CRYPTO_ALGORITHM_AES_ECB:return VIRTIO_CRYPTO_CIPHER_AES_ECB;
		case CRYPTO_ALGORITHM_AES_CBC:return VIRTIO_CRYPTO_CIPHER_AES_CBC;
		default:return UINT32_MAX;
	}
}

static uint32_t vc_read32(virtio_device*vdev,size_t offset,int*result){
	uint32_t value=0;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->read_config||!result)){
		if(result)*result=EINVAL;
		return 0;
	}
	*result=vdev->ops->read_config(vdev,offset,&value,sizeof(value));
	return *result?0:virtio_le32_to_cpu(value);
}

static uint64_t vc_read64(virtio_device*vdev,size_t offset,int*result){
	uint64_t value=0;
	if(unlikely(!vdev||!vdev->ops||!vdev->ops->read_config||!result)){
		if(result)*result=EINVAL;
		return 0;
	}
	*result=vdev->ops->read_config(vdev,offset,&value,sizeof(value));
	return *result?0:virtio_le64_to_cpu(value);
}

static int vc_refresh_ready(virtio_crypto*vc){
	uint32_t status=0;
	bool ready=false;
	int r;
	if(unlikely(!vc||!vc->vdev))return EINVAL;
	status=vc_read32(vc->vdev,offsetof(virtio_crypto_config,status),&r);
	if(!r&&(status&~VIRTIO_CRYPTO_S_HW_READY))r=EPROTO;
	if(!r)ready=(status&VIRTIO_CRYPTO_S_HW_READY)!=0;
	__atomic_store_n(&vc->hw_ready,ready,__ATOMIC_RELEASE);
	return r;
}

static void vc_config_changed(virtio_device*vdev){
	virtio_crypto*vc=vdev?vdev->driver_data:NULL;
	if(vc)(void)vc_refresh_ready(vc);
}

static int vc_status_errno(uint32_t status){
	switch(status){
		case VIRTIO_CRYPTO_OK:return 0;
		case VIRTIO_CRYPTO_BADMSG:return EBADMSG;
		case VIRTIO_CRYPTO_NOTSUPP:return ENOTSUP;
		case VIRTIO_CRYPTO_INVSESS:return EINVAL;
		case VIRTIO_CRYPTO_NOSPC:return ENOSPC;
		case VIRTIO_CRYPTO_KEY_REJECTED:return EKEYREJECTED;
		default:return EIO;
	}
}

static bool vc_irq(virtio_queue*vq){
	virtio_crypto*vc=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(unlikely(!vc||!vq))return false;
	if(vq==vc->ctrlq){
		if(virtio_queue_is_broken(vq))complete_all(&vc->ctrl_done);
		else complete(&vc->ctrl_done);
	}else if(vq==vc->dataq){
		if(virtio_queue_is_broken(vq))complete_all(&vc->data_done);
		else complete(&vc->data_done);
	}
	else return false;
	return true;
}

static int vc_wait_queue(
	virtio_crypto*vc,virtio_queue*vq,completion*done,void*expected,uint32_t*used
){
	void*cookie;
	uint32_t length=0;
	int r;
	if(unlikely(!vc||!vq||!done||!expected))RET(EINVAL);
	for(;;){
		if((cookie=virtio_queue_get_buf(vq,&length)))break;
		if(virtio_queue_is_broken(vq))RET(EIO);
		if(!sched_is_enabled()){
			cpu_relax();
			continue;
		}
		do{
			r=wait_for_completion_timeout(done,VIRTIO_CRYPTO_WAIT_POLL_MS);
		}while(r==EINTR);
		if(r==ENOTSUP)do{
			r=wait_for_completion(done);
		}while(r==EINTR);
		if(r&&r!=ETIMEDOUT)return r;
	}
	if(unlikely(cookie!=expected))RET(EIO);
	if(used)*used=length;
	return 0;
}

static int vc_create_session(
	virtio_crypto*vc,uint32_t algorithm,bool encrypt,
	const uint8_t*key,size_t key_length,uint64_t*session
){
	virtio_crypto_op_ctrl_req*ctrl=NULL;
	virtio_crypto_session_input*input=NULL;
	uint8_t*key_copy=NULL;
	virtio_sg sg[3];
	uint32_t used;
	int r;
	if(unlikely(!vc||!key||!session||!key_length))RET(EINVAL);
	if(unlikely(!(ctrl=zalloc(sizeof(*ctrl)))||!(input=zalloc(sizeof(*input)))||
		!(key_copy=malloc(key_length)))){
		r=ENOMEM;
		goto done;
	}
	memcpy(key_copy,key,key_length);
	ctrl->header.opcode=virtio_cpu_to_le32(VIRTIO_CRYPTO_CIPHER_CREATE_SESSION);
	ctrl->header.algo=virtio_cpu_to_le32(algorithm);
	ctrl->header.queue_id=virtio_cpu_to_le32(0);
	ctrl->sym_create_session.op_type=virtio_cpu_to_le32(VIRTIO_CRYPTO_SYM_OP_CIPHER);
	ctrl->sym_create_session.cipher.para.algo=virtio_cpu_to_le32(algorithm);
	ctrl->sym_create_session.cipher.para.keylen=virtio_cpu_to_le32((uint32_t)key_length);
	ctrl->sym_create_session.cipher.para.op=virtio_cpu_to_le32(
		encrypt?VIRTIO_CRYPTO_OP_ENCRYPT:VIRTIO_CRYPTO_OP_DECRYPT
	);
	input->status=virtio_cpu_to_le32(VIRTIO_CRYPTO_ERR);
	sg[0]=(virtio_sg){.addr=ctrl,.length=sizeof(*ctrl)};
	sg[1]=(virtio_sg){.addr=key_copy,.length=key_length};
	sg[2]=(virtio_sg){.addr=input,.length=sizeof(*input),.device_writes=true};
	completion_reinit(&vc->ctrl_done);
	if((r=virtio_queue_add(vc->ctrlq,sg,ARRAY_SIZE(sg),ctrl))!=0)goto done;
	virtio_queue_kick(vc->ctrlq);
	if((r=vc_wait_queue(vc,vc->ctrlq,&vc->ctrl_done,ctrl,&used))!=0)goto done;
	if(unlikely(used<sizeof(*input))){
		r=EIO;
		goto done;
	}
	r=vc_status_errno(virtio_le32_to_cpu(input->status));
	if(!r)*session=virtio_le64_to_cpu(input->session_id);
done:
	if(key_copy){
		memzero(key_copy,key_length);
		free(key_copy);
	}
	free(input),free(ctrl);
	return r;
}

static int vc_destroy_session(virtio_crypto*vc,uint64_t session){
	virtio_crypto_op_ctrl_req*ctrl;
	virtio_crypto_inhdr*status;
	virtio_sg sg[2];
	uint32_t used;
	int r;
	if(unlikely(!vc))RET(EINVAL);
	if(unlikely(!(ctrl=zalloc(sizeof(*ctrl)))||!(status=zalloc(sizeof(*status))))){
		free(ctrl),free(status);
		RET(ENOMEM);
	}
	ctrl->header.opcode=virtio_cpu_to_le32(VIRTIO_CRYPTO_CIPHER_DESTROY_SESSION);
	ctrl->header.queue_id=virtio_cpu_to_le32(0);
	ctrl->destroy_session.session_id=virtio_cpu_to_le64(session);
	status->status=VIRTIO_CRYPTO_ERR;
	sg[0]=(virtio_sg){.addr=ctrl,.length=sizeof(*ctrl)};
	sg[1]=(virtio_sg){.addr=status,.length=sizeof(*status),.device_writes=true};
	completion_reinit(&vc->ctrl_done);
	r=virtio_queue_add(vc->ctrlq,sg,ARRAY_SIZE(sg),ctrl);
	if(!r){
		virtio_queue_kick(vc->ctrlq);
		r=vc_wait_queue(vc,vc->ctrlq,&vc->ctrl_done,ctrl,&used);
		if(!r&&used<sizeof(*status))r=EIO;
		if(!r)r=vc_status_errno(status->status);
	}
	memzero(ctrl,sizeof(*ctrl));
	free(status),free(ctrl);
	return r;
}

static int vc_submit(crypto_provider*provider,crypto_request*request){
	virtio_crypto*vc=provider?provider->private:NULL;
	virtio_crypto_op_data_req*data=NULL;
	uint8_t*iv=NULL;
	uint8_t status=VIRTIO_CRYPTO_ERR;
	uint8_t decrypt_iv[CRYPTO_AES_BLOCK_SIZE]={0};
	virtio_sg sg[5];
	uint64_t session=0;
	uint32_t algorithm,used;
	size_t count=0;
	int r,destroy;
	if(unlikely(!vc||!request))RET(EINVAL);
	if(unlikely(!__atomic_load_n(&vc->hw_ready,__ATOMIC_ACQUIRE)))RET(ENODEV);
	if(!request->length)return 0;
	algorithm=vc_cipher_bit(request->algorithm);
	if(unlikely(algorithm==UINT32_MAX))RET(ENOTSUP);
	if((r=vc_create_session(vc,algorithm,request->encrypt,request->key,request->key_length,&session))!=0)return r;
	if(unlikely(!(data=zalloc(sizeof(*data))))){
		destroy=vc_destroy_session(vc,session);
		return destroy?:ENOMEM;
	}
	if(request->algorithm==CRYPTO_ALGORITHM_AES_CBC){
		if(unlikely(!(iv=malloc(CRYPTO_AES_BLOCK_SIZE)))){
			r=ENOMEM;
			goto finish;
		}
		memcpy(iv,request->iv,CRYPTO_AES_BLOCK_SIZE);
		if(!request->encrypt){
			memcpy(
				decrypt_iv,(const uint8_t*)request->src+request->length-CRYPTO_AES_BLOCK_SIZE,
				CRYPTO_AES_BLOCK_SIZE
			);
		}
	}
	data->header.opcode=virtio_cpu_to_le32(
		request->encrypt?VIRTIO_CRYPTO_CIPHER_ENCRYPT:VIRTIO_CRYPTO_CIPHER_DECRYPT
	);
	data->header.algo=virtio_cpu_to_le32(algorithm);
	data->header.session_id=virtio_cpu_to_le64(session);
	data->sym_req.op_type=virtio_cpu_to_le32(VIRTIO_CRYPTO_SYM_OP_CIPHER);
	data->sym_req.cipher.para.iv_len=virtio_cpu_to_le32(iv?CRYPTO_AES_BLOCK_SIZE:0);
	data->sym_req.cipher.para.src_data_len=virtio_cpu_to_le32((uint32_t)request->length);
	data->sym_req.cipher.para.dst_data_len=virtio_cpu_to_le32((uint32_t)request->length);
	sg[count++]=(virtio_sg){.addr=data,.length=sizeof(*data)};
	if(iv)sg[count++]=(virtio_sg){.addr=iv,.length=CRYPTO_AES_BLOCK_SIZE};
	sg[count++]=(virtio_sg){.addr=(void*)request->src,.length=request->length};
	sg[count++]=(virtio_sg){.addr=request->dst,.length=request->length,.device_writes=true};
	sg[count++]=(virtio_sg){.addr=&status,.length=sizeof(status),.device_writes=true};
	completion_reinit(&vc->data_done);
	r=virtio_queue_add(vc->dataq,sg,count,data);
	if(!r){
		virtio_queue_kick(vc->dataq);
		r=vc_wait_queue(vc,vc->dataq,&vc->data_done,data,&used);
		if(!r&&used<sizeof(status))r=EIO;
		if(!r)r=vc_status_errno(status);
	}
	if(!r&&iv){
		const uint8_t*last=request->encrypt?
			(uint8_t*)request->dst+request->length-CRYPTO_AES_BLOCK_SIZE:
			decrypt_iv;
		memcpy(request->iv,last,CRYPTO_AES_BLOCK_SIZE);
	}
finish:
	memzero(decrypt_iv,sizeof(decrypt_iv));
	if(iv){
		memzero(iv,CRYPTO_AES_BLOCK_SIZE);
		free(iv);
	}
	free(data);
	destroy=vc_destroy_session(vc,session);
	if(!r)r=destroy;
	return r;
}

static bool vc_supports_cipher(virtio_crypto*vc,crypto_algorithm algorithm){
	uint32_t bit=vc_cipher_bit(algorithm);
	if(!vc||bit==UINT32_MAX||!(vc->crypto_services&BIT(VIRTIO_CRYPTO_SERVICE_CIPHER)))return false;
	return bit<32U?(vc->cipher_algo_l&BIT(bit))!=0:
		(vc->cipher_algo_h&BIT(bit-32U))!=0;
}

static bool vc_supports(crypto_provider*provider,crypto_algorithm algorithm){
	virtio_crypto*vc=provider?provider->private:NULL;
	if(!vc||!__atomic_load_n(&vc->hw_ready,__ATOMIC_ACQUIRE))return false;
	return vc_supports_cipher(vc,algorithm);
}

static bool vc_accepts(crypto_provider*provider,const crypto_request*request){
	virtio_crypto*vc=provider?provider->private:NULL;
	size_t overhead;
	if(!vc||!request||!vc_supports(provider,request->algorithm))return false;
	if(request->key_length>UINT32_MAX)return false;
	if(request->key_length>vc->max_cipher_key_len)return false;
	if(request->length>UINT32_MAX)return false;
	overhead=sizeof(uint8_t)+
		(request->algorithm==CRYPTO_ALGORITHM_AES_CBC?
		CRYPTO_AES_BLOCK_SIZE:0U);
	if(vc->max_size<overhead||
		request->length>(vc->max_size-overhead)/2U)return false;
	return true;
}

static const crypto_provider_ops vc_ops={
	.supports=vc_supports,
	.accepts=vc_accepts,
	.submit=vc_submit,
};

static void vc_stop(virtio_crypto*vc){
	int r;
	if(!vc||!vc->vdev)return;
	vc->vdev->config_changed=NULL;
	__atomic_store_n(&vc->hw_ready,false,__ATOMIC_RELEASE);
	if(vc->provider_registered){
		do{
			r=crypto_provider_unregister(&vc->provider);
			if(r==EBUSY){
				if(sched_is_enabled())task_yield();
				else cpu_relax();
			}
		}while(r==EBUSY);
		vc->provider_registered=false;
	}
	if(vc->dataq)virtio_queue_set_callback(vc->dataq,NULL);
	if(vc->ctrlq)virtio_queue_set_callback(vc->ctrlq,NULL);
	virtio_reset_device(vc->vdev);
	virtio_synchronize_interrupts(vc->vdev);
	if(vc->dataq)virtio_queue_delete(vc->dataq),vc->dataq=NULL;
	if(vc->ctrlq)virtio_queue_delete(vc->ctrlq),vc->ctrlq=NULL;
}

static int vc_probe(virtio_device*vdev){
	virtio_crypto*vc;
	uint32_t max_dataqueues;
	uint16_t data_size,ctrl_size;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_CRYPTO))RET(EINVAL);
	if(unlikely(!(vc=zalloc(sizeof(*vc)))))RET(ENOMEM);
	vc->vdev=vdev;
	vdev->driver_data=vc;
	completion_init(&vc->data_done,"virtio-crypto-data");
	completion_init(&vc->ctrl_done,"virtio-crypto-control");
	if((r=virtio_negotiate_features(vdev,0))!=0)goto fail;
	if((r=vc_refresh_ready(vc))!=0)goto fail;
	vc->crypto_services=vc_read32(vdev,offsetof(virtio_crypto_config,crypto_services),&r);
	if(r)goto fail;
	vc->cipher_algo_l=vc_read32(vdev,offsetof(virtio_crypto_config,cipher_algo_l),&r);
	if(r)goto fail;
	vc->cipher_algo_h=vc_read32(vdev,offsetof(virtio_crypto_config,cipher_algo_h),&r);
	if(r)goto fail;
	vc->max_cipher_key_len=vc_read32(vdev,offsetof(virtio_crypto_config,max_cipher_key_len),&r);
	if(r)goto fail;
	vc->max_size=vc_read64(vdev,offsetof(virtio_crypto_config,max_size),&r);
	if(r)goto fail;
	max_dataqueues=vc_read32(vdev,offsetof(virtio_crypto_config,max_dataqueues),&r);
	if(r)goto fail;
	if(max_dataqueues>UINT16_MAX){
		r=ERANGE;
		goto fail;
	}
	vc->max_dataqueues=max_dataqueues?:1U;
	vc->provider.private=vc;
	if(!vc_supports_cipher(vc,CRYPTO_ALGORITHM_AES_ECB)&&
		!vc_supports_cipher(vc,CRYPTO_ALGORITHM_AES_CBC)){
		r=ENOTSUP;
		goto fail;
	}
	data_size=vdev->ops->get_queue_size(vdev,0);
	ctrl_size=vdev->ops->get_queue_size(vdev,(uint16_t)vc->max_dataqueues);
	if(data_size<VIRTIO_CRYPTO_QUEUE_MIN||ctrl_size<VIRTIO_CRYPTO_CTRL_QUEUE_MIN){
		r=ENOSPC;
		goto fail;
	}
	if(!(vc->dataq=virtio_queue_create(vdev,0,data_size))||
		!(vc->ctrlq=virtio_queue_create(vdev,(uint16_t)vc->max_dataqueues,ctrl_size))){
		r=errno?:ENOMEM;
		goto fail;
	}
	virtio_queue_set_callback(vc->dataq,vc_irq);
	virtio_queue_set_callback(vc->ctrlq,vc_irq);
	vc->provider=(crypto_provider){
		.name="virtio-crypto",
		.dev=vdev->dev,
		.ops=&vc_ops,
		.priority=150,
		.private=vc,
	};
	vdev->config_changed=vc_config_changed;
	if((r=vc_refresh_ready(vc))!=0)goto fail;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail;
	if((r=crypto_provider_register(&vc->provider))!=0)goto fail;
	vc->provider_registered=true;
	dev_info(
		vdev->dev,"VirtIO crypto AES provider registered (queues=%u, hardware %s)",
		vc->max_dataqueues,__atomic_load_n(&vc->hw_ready,__ATOMIC_ACQUIRE)?"ready":"not ready"
	);
	return 0;
fail:
	vc_stop(vc);
	vdev->driver_data=NULL;
	free(vc);
	return r;
}

static void vc_remove(virtio_device*vdev){
	virtio_crypto*vc=vdev?vdev->driver_data:NULL;
	if(!vc)return;
	vc_stop(vc);
	vdev->driver_data=NULL;
	free(vc);
}

static const virtio_device_id vc_ids[]={
	{VIRTIO_ID_CRYPTO,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vc_driver={
	.name="virtio-crypto",
	.ids=vc_ids,
	.features=0,
	.probe=vc_probe,
	.remove=vc_remove,
};

static void vc_register(void){
	int r=virtio_register_driver(&vc_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-crypto: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(vc_register);
