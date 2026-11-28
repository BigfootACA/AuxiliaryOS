/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-metadata"
#include"keymint.h"
#include<kernel/storage/crypto-readonly.h>
#include<kernel/storage/ufs-readonly.h>
#include<kernel/fs/f2fs.h>
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>

int qcom_keymint_metadata_probe(void*data,const uint8_t*wrapped,size_t size){
	qcom_keymint_metadata*m=data;
	blk_crypto_readonly*v;
	bool bound=false;
	int r,cleanup;
	if(!m||!m->disk||m->retained||!qcom_ufs_readonly_ready(m->disk))return EROFS;
	if(!(v=zalloc(sizeof(*v))))return ENOMEM;
	r=blk_crypto_readonly_init(v,m->disk,wrapped,size);
	if(r)goto free;
	r=qcom_ufs_readonly_bind(m->disk,&v->key);
	if(r)goto destroy;
	bound=true;
	r=blk_crypto_readonly_start(v);
	log_debug("volatile metadata slot start r=%d",r);
#if defined(CONFIG_F2FS_FS) && CONFIG_F2FS_FS
	if(!r)r=f2fs_readonly_probe(&v->disk);
#else
	if(!r)r=ENOTSUP;
#endif
destroy:
	cleanup=blk_crypto_readonly_destroy(v);
	if(cleanup){
		m->retained=true;
		log_error("retaining private key/view/source; quiesce or clear r=%d; no retry",cleanup);
		return r?:cleanup;
	}
	if(bound){
		cleanup=qcom_ufs_readonly_finish(m->disk,&v->key);
		if(cleanup==EBUSY){m->retained=true;return cleanup;}
		if(!r)r=cleanup;
	}
free:
	crypto_memzero(v,sizeof(*v));
	free(v);
	log_debug("metadata read-only continuation r=%d",r);
	return r;
}
