/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"qce-driver.h"
#include<kernel/crypt/hash.h>
extern int crypto_software_aes_submit(crypto_request*r);

static int qce_fallback(crypto_request*r,int error){
	if(error!=EIO&&error!=ENXIO&&error!=ETIMEDOUT&&error!=ENOMEM)return error;
	if(crypto_hash_size(r->algorithm)){
		crypto_hash*h=crypto_hash_create(r->algorithm);
		if(!h)return error;
		int ret=crypto_hash_update(h,r->src,r->length);
		if(!ret)ret=crypto_hash_final(h,r->digest,r->digest_length);
		crypto_hash_free(h);
		return ret;
	}
	if(r->algorithm==CRYPTO_ALGORITHM_HMAC_SHA1||r->algorithm==CRYPTO_ALGORITHM_HMAC_SHA256)
		return crypto_hmac(r->algorithm,r->auth_key,r->auth_key_length,r->src,r->length,r->digest,r->digest_length);
	if(r->algorithm==CRYPTO_ALGORITHM_AES_ECB||r->algorithm==CRYPTO_ALGORITHM_AES_CBC||
		r->algorithm==CRYPTO_ALGORITHM_AES_CTR||r->algorithm==CRYPTO_ALGORITHM_AES_XTS||
		r->algorithm==CRYPTO_ALGORITHM_AES_CCM||r->algorithm==CRYPTO_ALGORITHM_AES_CCM_RFC4309||
		r->algorithm==CRYPTO_ALGORITHM_AES_CMAC)return crypto_software_aes_submit(r);
	return error;
}

static int qce_submit(crypto_provider*provider,crypto_request*r){
	qce_device*qce=provider?provider->private:NULL;
	unsigned flags;
	if(!qce||!r||(flags=qce_algorithm_flags(r->algorithm))==0)return EINVAL;
	if(!qce_supports(provider,r->algorithm))return ENOTSUP;
	int ret=ENOTSUP;
	if((flags&QCE_F_HMAC)&&(flags&(QCE_F_AES|QCE_F_DES|QCE_F_3DES)))ret=qce_submit_authenc(qce,r,flags);
	else if(flags&QCE_F_CCM)ret=qce_submit_ccm(qce,r,flags);
	else if(flags&QCE_F_CMAC)ret=qce_submit_hash(qce,r,flags);
	else if(flags&(QCE_F_ECB|QCE_F_CBC|QCE_F_CTR|QCE_F_XTS))ret=qce_submit_cipher(qce,r,flags);
	else if((flags&(QCE_F_SHA1|QCE_F_SHA256))&&!(flags&(QCE_F_AES|QCE_F_DES|QCE_F_3DES)))ret=qce_submit_hash(qce,r,flags);
	return ret?qce_fallback(r,ret):0;
}

static bool qce_accepts(crypto_provider*provider,const crypto_request*r){
	unsigned flags;
	size_t total,header,assoc_length,key_length;
	if(!provider||!r||!qce_supports(provider,r->algorithm)||!(flags=qce_algorithm_flags(r->algorithm)))return false;
	if(flags&QCE_F_CMAC)return r->length&&r->length<=QCE_MAX_SEGMENT_SIZE&&(r->key_length==16||r->key_length==32);
	if((flags&QCE_F_HMAC)&&(flags&(QCE_F_AES|QCE_F_DES|QCE_F_3DES))){
		if(qce_validate_cipher_hardware(flags,r)!=0||!r->length||r->associated_data_length>QCE_MAX_ASSOC_OFFSET)return false;
		return r->associated_data_length<=QCE_MAX_SEGMENT_SIZE-r->length;
	}
	if(flags&QCE_F_CCM){
		key_length=(flags&QCE_F_RFC4309)?r->key_length-QCE_CCM_RFC4309_SALT_SIZE:r->key_length;
		if(key_length==24U||((flags&QCE_F_RFC4309)&&r->associated_data_length!=8U&&r->associated_data_length!=12U))return false;
		header=r->associated_data_length?(r->associated_data_length<0xff00U?2U:6U):0U;
		if(r->associated_data_length>UINT32_MAX||r->associated_data_length>SIZE_MAX-header||r->associated_data_length+header>SIZE_MAX-15U)return false;
		assoc_length=r->associated_data_length?round_up(r->associated_data_length+header,16U):0U;
		if(assoc_length>QCE_MAX_ASSOC_OFFSET||r->length>UINT32_MAX||assoc_length>UINT32_MAX-r->length)return false;
		if(!(flags&QCE_F_RFC4309)){
			unsigned length_bytes=(unsigned)r->iv[0]+1U;
			if(length_bytes<2U||length_bytes>8U||(length_bytes<sizeof(size_t)&&r->length>(((size_t)1U<<(length_bytes*8U))-1U)))return false;
		}
		return r->length||!r->encrypt;
	}
	if(flags&(QCE_F_ECB|QCE_F_CBC|QCE_F_CTR|QCE_F_XTS))return !r->length||qce_validate_cipher_hardware(flags,r)==0;
	if(flags&(QCE_F_SHA1|QCE_F_SHA256))return r->length<=UINT32_MAX;
	total=r->associated_data_length+r->length;
	return total<=UINT32_MAX;
}

const crypto_provider_ops qce_crypto_ops={
	.supports=qce_supports,
	.accepts=qce_accepts,
	.submit=qce_submit,
};

static void qce_release(qce_device*qce){
	if(!qce)return;
	if(qce->tx_channel){
		dma_release_chan(qce->tx_channel);
		qce->tx_channel=NULL;
	}
	if(qce->rx_channel){
		dma_release_chan(qce->rx_channel);
		qce->rx_channel=NULL;
	}
	if(qce->memory_path){
		icc_put(qce->memory_path);
		qce->memory_path=NULL;
	}
	for(unsigned i=ARRAY_SIZE(qce->clocks);i>0;i--)if(qce->clocks[i-1U]){
		clk_disable_unprepare(qce->clocks[i-1U]);
		clk_put(qce->clocks[i-1U]);
		qce->clocks[i-1U]=NULL;
	}
}

static int qce_get_resources(qce_device*qce){
	static const char*const clock_names[]={"iface","bus","core"};
	dma_slave_config config={
		.src_addr_width=DMA_SLAVE_BUSWIDTH_4_BYTES,
		.dst_addr_width=DMA_SLAVE_BUSWIDTH_4_BYTES,
		.src_maxburst=QCE_BAM_BURST_SIZE,
		.dst_maxburst=QCE_BAM_BURST_SIZE,
	};
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(clock_names);i++){
		errno=0;
		qce->clocks[i]=clk_get_optional(qce->dev,clock_names[i]);
		if(!qce->clocks[i]&&errno)return errno;
		if(qce->clocks[i]&&(r=clk_prepare_enable(qce->clocks[i]))!=0)return r;
	}
	errno=0;
	qce->memory_path=icc_get_optional(qce->dev,"memory");
	if(!qce->memory_path&&errno)return errno;
	if(qce->memory_path&&(r=icc_set_bw(qce->memory_path,QCE_DEFAULT_MEM_BANDWIDTH,QCE_DEFAULT_MEM_BANDWIDTH))!=0)return r;
	if(!(qce->rx_channel=dma_request_chan(qce->dev,"rx")))return EPROBE_DEFER;
	if(!(qce->tx_channel=dma_request_chan(qce->dev,"tx")))return EPROBE_DEFER;
	config.direction=DMA_MEM_TO_DEV;
	if((r=dmaengine_slave_config(qce->rx_channel,&config))!=0)return r;
	config.direction=DMA_DEV_TO_MEM;
	if((r=dmaengine_slave_config(qce->tx_channel,&config))!=0)return r;
	return 0;
}

static int qce_probe_check(device*dev){
	if(unlikely(!dev||!dev->data||!dev->res||dev->res->next||dev->res->length<QCE_MINIMUM_MMIO_SIZE||dev->res->length>SIZE_MAX))return ENODEV;
	if(of_is_compatible(&dev->of,"qcom,qcedev")){
		fdt tree=of_node_get_fdt(&dev->of);
		/* Legacy pipe-pair properties do not supply DMA-engine channels. */
		if(!tree||fdt_stringlist_search(tree,dev->of.node,"dma-names","rx")<0||
			fdt_stringlist_search(tree,dev->of.node,"dma-names","tx")<0){
			dev_info(dev,"legacy QCE binding without RX/TX DMA channels is not supported");
			return ENODEV;
		}
	}
	return 0;
}

static int qce_probe(device*dev){
	qce_device*qce;
	uint32_t version,pipe_sets;
	int r;
	if((r=qce_probe_check(dev))!=0)return r;
	qce=dev->data;
	memzero(qce,sizeof(*qce));
	qce->dev=dev;
	qce->base=(uint8_t*)(uintptr_t)dev->res->base;
	qce->size=(size_t)dev->res->length;
	if((r=qce_get_resources(qce))!=0)goto fail;
	version=qce_read(qce,QCE_REG_VERSION);
	qce->major=(version&QCE_VERSION_MAJOR_MASK)>>QCE_VERSION_MAJOR_SHIFT;
	qce->minor=(version&QCE_VERSION_MINOR_MASK)>>QCE_VERSION_MINOR_SHIFT;
	qce->step=(version&QCE_VERSION_STEP_MASK)>>QCE_VERSION_STEP_SHIFT;
	if(!qce->major||(qce->major==5U&&!qce->minor)){
		r=ENODEV;
		goto fail;
	}
	if((qce->rx_channel->id&1U)||qce->tx_channel->id!=qce->rx_channel->id+1U){
		r=EINVAL;
		goto fail;
	}
	qce->pipe_pair=qce->rx_channel->id>>1U;
	if(qce->pipe_pair>15U){
		r=ERANGE;
		goto fail;
	}
	qce->engines=qce_read(qce,QCE_REG_ENGINES_AVAIL);
	pipe_sets=(qce->engines&QCE_ENGINE_PIPE_SETS_MASK)>>QCE_ENGINE_PIPE_SETS_SHIFT;
	if(pipe_sets&&qce->pipe_pair>=pipe_sets){
		r=ERANGE;
		goto fail;
	}
	if(!(qce->engines&(QCE_ENGINE_AES|QCE_ENGINE_DES|QCE_ENGINE_SHA))){
		r=ENODEV;
		goto fail;
	}
	qce->provider=(crypto_provider){
		.name=dev->id,
		.dev=dev,
		.ops=&qce_crypto_ops,
		.priority=175,
		.private=qce,
	};
	if((r=crypto_provider_register(&qce->provider))!=0)goto fail;
	qce->provider_registered=true;
	dev_info(qce->dev,"QCE %u.%u.%u, BAM pipes %u/%u, engines %#x",qce->major,qce->minor,qce->step,qce->rx_channel->id,qce->tx_channel->id,qce->engines);
	return 0;
fail:
	qce_release(qce);
	return r;
}

static int qce_remove(device*dev){
	qce_device*qce=dev?dev->data:NULL;
	int r;
	if(!qce)return EINVAL;
	if(qce->provider_registered){
		if((r=crypto_provider_unregister(&qce->provider))!=0)return r;
		qce->provider_registered=false;
	}
	qce_clear_keys(qce);
	qce_release(qce);
	return 0;
}

#endif
#define QCE_MATCH(_compatible) {.compatible=(_compatible),.data=NULL}
static const of_match qce_matches[]={
	QCE_MATCH("qcom,crypto-v5.1"),
	QCE_MATCH("qcom,crypto-v5.4"),
	QCE_MATCH("qcom,qce"),
	QCE_MATCH("qcom,qcedev"),
	QCE_MATCH("qcom,ipq4019-qce"),
	QCE_MATCH("qcom,sm8150-qce"),
	QCE_MATCH("qcom,ipq6018-qce"),
	QCE_MATCH("qcom,ipq8074-qce"),
	QCE_MATCH("qcom,ipq9574-qce"),
	QCE_MATCH("qcom,msm8996-qce"),
	QCE_MATCH("qcom,qcm2290-qce"),
	QCE_MATCH("qcom,sdm845-qce"),
	QCE_MATCH("qcom,sm6115-qce"),
	QCE_MATCH("qcom,kaanapali-qce"),
	QCE_MATCH("qcom,qcs615-qce"),
	QCE_MATCH("qcom,qcs8300-qce"),
	QCE_MATCH("qcom,sa8775p-qce"),
	QCE_MATCH("qcom,sc7280-qce"),
	QCE_MATCH("qcom,sm6350-qce"),
	QCE_MATCH("qcom,sm8250-qce"),
	QCE_MATCH("qcom,sm8350-qce"),
	QCE_MATCH("qcom,sm8450-qce"),
	QCE_MATCH("qcom,sm8550-qce"),
	QCE_MATCH("qcom,sm8650-qce"),
	QCE_MATCH("qcom,sm8750-qce"),
	QCE_MATCH("qcom,x1e80100-qce"),
	{NULL,NULL},
};
#undef QCE_MATCH

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(qcom_qce_acpi,qce_matches,false);
#else
extern const struct driver_acpi_ops qcom_qce_acpi;

static driver qce_driver={
	.acpi=&qcom_qce_acpi,
	.id="qcom-qce",
	.name="Qualcomm Crypto Engine",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qce_device),
	.probe=qce_probe,
	.probe_check=qce_probe_check,
	.remove=qce_remove,
	.of=(of_match*)qce_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(qce_driver);
#endif
