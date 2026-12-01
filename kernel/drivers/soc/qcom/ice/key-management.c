/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm ICE wrapped-key management and provider lifecycle. */

#define TAG "qcom-ice"
#include"qcom-ice.h"

static int native_set(void*data,uint32_t index,const uint8_t*key,size_t size,bool*retained){
	(void)data;
	return qcom_scm_ice_set_wrapped_key(index,key,size,retained);
}

static int native_clear(void*data,uint32_t index){
	(void)data;
	return qcom_scm_ice_clear_wrapped_key(index);
}

const qcom_ice_wrapped_ops qcom_ice_wrapped_native_ops={.set=native_set,.clear=native_clear};

int qcom_ice_evict_key(qcom_ice*ice,unsigned slot){
	uint32_t translated=slot;
	int r;
	if(unlikely(!ice||!ice->ready||ice->removing))return ENODEV;
	if(unlikely(!ice->key_programming_available))return ENOTSUP;
	if(unlikely(!ice->clocks_enabled))return EAGAIN;
	if(ice->use_hwkm){
		if(ice->wrapped_retained)return EBUSY;
		if(!ice->hwkm_initialized)return EAGAIN;
		if(!ice->wrapped_ops||!ice->wrapped_ops->clear)return ENOTSUP;
		if((r=qcom_ice_translate_slot(ice,slot,&translated))!=0)return r;
		if((r=qcom_ice_disable_slot(ice,slot)))return r;
		r=ice->wrapped_ops->clear(ice->wrapped_data,translated);
		dev_debug(ice->dev,"wrapped clear slot=%u HWKM_slot=%u r=%d",slot,translated,r);
		return r;
	}
	return qcom_scm_ice_invalidate_key(translated);
}

unsigned qcom_ice_get_supported_key_type(qcom_ice*ice){
	if(!ice||!ice->key_programming_available)return 0;
	if(ice&&ice->use_hwkm)return BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	return BLK_CRYPTO_KEY_TYPE_RAW;
}

int qcom_ice_derive_sw_secret(
	qcom_ice*ice,const uint8_t*ephemeral_key,size_t ephemeral_key_size,uint8_t secret[QCOM_ICE_SW_SECRET_SIZE]
){
	int r;
	if(unlikely(!ice||!ice->ready||ice->removing))return ENODEV;
	if(unlikely(!ice->key_programming_available))return ENOTSUP;
	if(unlikely(!ice->use_hwkm))return ENOTSUP;
	if(unlikely(!ephemeral_key||!secret))return EINVAL;
	r=qcom_scm_derive_sw_secret(ephemeral_key,ephemeral_key_size,secret,QCOM_ICE_SW_SECRET_SIZE);
	if(r==EIO||r==EINVAL)return EBADMSG;
	return r;
}

static size_t qcom_ice_wrapped_key_size(const qcom_ice*ice){
	if(ice&&ice->hwkm_version==QCOM_ICE_HWKM_V1)return QCOM_ICE_HWKM_WRAPPED_KEY_SIZE_V1;
	return QCOM_ICE_HWKM_WRAPPED_KEY_SIZE_V2;
}

int qcom_ice_generate_key(qcom_ice*ice,uint8_t long_term_key[QCOM_ICE_MAX_WRAPPED_KEY_SIZE]){
	size_t size;
	int r;
	if(unlikely(!ice||!ice->ready||ice->removing))return ENODEV;
	if(unlikely(!ice->key_programming_available))return ENOTSUP;
	if(unlikely(!ice->use_hwkm))return ENOTSUP;
	if(unlikely(!long_term_key))return EINVAL;
	size=qcom_ice_wrapped_key_size(ice);
	r=qcom_scm_generate_ice_key(long_term_key,size);
	if(r)return r;
	return (int)size;
}

int qcom_ice_prepare_key(
	qcom_ice*ice,const uint8_t*long_term_key,size_t long_term_key_size,uint8_t ephemeral_key[QCOM_ICE_MAX_WRAPPED_KEY_SIZE]
){
	size_t size;
	int r;
	if(unlikely(!ice||!ice->ready||ice->removing))return ENODEV;
	if(unlikely(!ice->key_programming_available))return ENOTSUP;
	if(unlikely(!ice->use_hwkm))return ENOTSUP;
	if(unlikely(!long_term_key||!ephemeral_key))return EINVAL;
	size=qcom_ice_wrapped_key_size(ice);
	r=qcom_scm_prepare_ice_key(long_term_key,long_term_key_size,ephemeral_key,size);
	if(r==EIO||r==EINVAL)return EBADMSG;
	if(r)return r;
	return (int)size;
}

int qcom_ice_import_key(
	qcom_ice*ice,const uint8_t*raw_key,size_t raw_key_size,uint8_t long_term_key[QCOM_ICE_MAX_WRAPPED_KEY_SIZE]
){
	size_t size;
	int r;
	if(unlikely(!ice||!ice->ready||ice->removing))return ENODEV;
	if(unlikely(!ice->key_programming_available))return ENOTSUP;
	if(unlikely(!ice->use_hwkm))return ENOTSUP;
	if(unlikely(!raw_key||!raw_key_size||!long_term_key))return EINVAL;
	size=qcom_ice_wrapped_key_size(ice);
	r=qcom_scm_import_ice_key(raw_key,raw_key_size,long_term_key,size);
	if(r)return r;
	return (int)size;
}

static void qcom_ice_cleanup(qcom_ice*ice){
	if(!ice)return;
	qcom_ice_put_clocks(ice);
	ice->ready=false;
	ice->hardware_supported=false;
	ice->key_programming_available=false;
	ice->hwkm_initialized=false;
}

static int qcom_ice_initialize(qcom_ice*ice,device*dev,device_mem*resource,bool provider){
	int r;
	if(unlikely(!ice||!dev||!resource||!resource->length))return EINVAL;
	if(unlikely(resource->base>UINTN_MAX||resource->length>SIZE_MAX))return ERANGE;
	if(unlikely(resource->length-1U>UINTN_MAX-(uintn_t)resource->base))return ERANGE;
	memzero(ice,sizeof(*ice));
	spinlock_init(&ice->lock);
	ice->dev=dev;
	ice->wrapped_ops=&qcom_ice_wrapped_native_ops;
	ice->base=(uint8_t*)(uintn_t)resource->base;
	ice->length=(size_t)resource->length;
	ice->provider=provider;
	if(!qcom_scm_is_available())return EPROBE_DEFER;
	if((r=qcom_ice_get_clocks(ice))!=0)return r;
	if((r=qcom_ice_check_supported(ice))!=0){
		if(r==ENOTSUP){
			ice->ready=true;
			return qcom_ice_suspend(ice);
		}
		qcom_ice_cleanup(ice);
		return r;
	}
	ice->hardware_supported=true;
	ice->key_programming_available=ice->use_hwkm||qcom_scm_ice_available();
	ice->ready=true;
	return qcom_ice_suspend(ice);
}

int qcom_ice_get_reference(qcom_ice*ice){
	uintn_t flags;
	int r;
	if(unlikely(!ice))return EINVAL;
	flags=spinlock_lock_irqsave(&ice->lock);
	if(!ice->ready||ice->removing)r=EPROBE_DEFER;
	else if(!ice->hardware_supported)r=ENOTSUP;
	else if(ice->users==UINT_MAX)r=EOVERFLOW;
	else{
		ice->users++;
		r=0;
	}
	spinlock_unlock_irqrestore(&ice->lock,flags);
	return r;
}

qcom_ice*qcom_ice_get(device*consumer){
	device_mem*legacy;
	qcom_ice*ice;
	of_phandle_args args;
	device*provider;
	int r;
	if(unlikely(!consumer))EPRET(EINVAL);
	legacy=qcom_ice_named_resource(consumer,"ice");
	if(legacy){
		ice=zalloc(sizeof(*ice));
		if(unlikely(!ice))EPRET(ENOMEM);
		if((r=qcom_ice_initialize(ice,consumer,legacy,false))!=0){
			free(ice);
			EPRET(r);
		}
		if((r=qcom_ice_get_reference(ice))!=0){
			qcom_ice_cleanup(ice);
			free(ice);
			EPRET(r);
		}
		return ice;
	}
	r=of_parse_phandle_with_fixed_args(&consumer->of,"qcom,ice",0,0,&args);
	if(r==ENOENT)r=of_parse_phandle_with_fixed_args(&consumer->of,"ufs-qcom-crypto",0,0,&args);
	if(r)EPRET(r);
	if(!of_is_enabled(&args.node))EPRET(ENOENT);
	provider=device_find_by_node(of_node_get_fdt(&args.node),args.node.node);
	if(!provider||provider->status!=DEVICE_STARTED)EPRET(EPROBE_DEFER);
	if(!provider->driver||strcmp(provider->driver->id,"qcom-ice")!=0)EPRET(EPROBE_DEFER);
	ice=provider->data;
	if(unlikely(!ice))EPRET(EPROBE_DEFER);
	r=qcom_ice_get_reference(ice);
	if(r)EPRET(r);
	return ice;
}

void qcom_ice_put(qcom_ice*ice){
	uintn_t flags;
	bool release=false;
	if(!ice)return;
	flags=spinlock_lock_irqsave(&ice->lock);
	if(unlikely(!ice->users))WARN_ON(true);
	else if(!--ice->users&&!ice->provider)release=true;
	spinlock_unlock_irqrestore(&ice->lock,flags);
	if(release){
		qcom_ice_cleanup(ice);
		free(ice);
	}
}

static int qcom_ice_probe(device*dev){
	qcom_ice*ice;
	if(unlikely(!dev||!dev->data||!dev->res||dev->res->next))return EINVAL;
	ice=dev->data;
	return qcom_ice_initialize(ice,dev,dev->res,true);
}

static int qcom_ice_remove(device*dev){
	qcom_ice*ice;
	uintn_t flags;
	if(unlikely(!dev||!dev->data))return EINVAL;
	ice=dev->data;
	flags=spinlock_lock_irqsave(&ice->lock);
	ice->removing=true;
	if(ice->users){
		ice->removing=false;
		spinlock_unlock_irqrestore(&ice->lock,flags);
		return EBUSY;
	}
	ice->ready=false;
	spinlock_unlock_irqrestore(&ice->lock,flags);
	qcom_ice_cleanup(ice);
	return 0;
}

static const of_match qcom_ice_matches[]={
	{"qcom,ice",NULL},
	{"qcom,eliza-inline-crypto-engine",NULL},
	{"qcom,kaanapali-inline-crypto-engine",NULL},
	{"qcom,milos-inline-crypto-engine",NULL},
	{"qcom,qcs8300-inline-crypto-engine",NULL},
	{"qcom,sa8775p-inline-crypto-engine",NULL},
	{"qcom,sc7180-inline-crypto-engine",NULL},
	{"qcom,sc7280-inline-crypto-engine",NULL},
	{"qcom,sm8450-inline-crypto-engine",NULL},
	{"qcom,sm8550-inline-crypto-engine",NULL},
	{"qcom,sm8650-inline-crypto-engine",NULL},
	{"qcom,sm8750-inline-crypto-engine",NULL},
	{"qcom,inline-crypto-engine",NULL},
	{NULL,NULL},
};

static driver qcom_ice_driver={
	.id="qcom-ice",
	.name="Qualcomm Inline Crypto Engine",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_ice),
	.probe=qcom_ice_probe,
	.remove=qcom_ice_remove,
	.of=(of_match*)qcom_ice_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(qcom_ice_driver);
