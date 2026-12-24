/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm QSEE raw log buffer, based on Linux qcom_qsee_log.c. */

#define TAG "qcom-qsee-log"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/core/kexec.h>
#include<kernel/task/workqueue.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>
#include"qcom-qsee-log.h"

#define QSEE_LOG_DIAG_FEATURE_ID   6U
#define QSEE_LOG_LEGACY_SIZE       (32U*1024U)
#define QSEE_LOG_V2_SIZE           (128U*1024U)
#define QSEE_LOG_MAJOR_SHIFT       22U
#define QSEE_LOG_MINOR_SHIFT       12U
#define QSEE_LOG_VERSION_MASK      0x3ffU
#define QSEE_LOG_DIAG_MAJOR_V9     9U
#define QSEE_LOG_DIAG_MINOR_V2     2U
#define QSEE_LOG_DIAG_MINOR_V21    3U
#define QSEE_LOG_DIAG_MINOR_V22    4U
#define QSEE_LOG_CHUNK             4096U
#define QSEE_LOG_POLL_MS           1000U
#define QSEE_LOG_PATH              "/kernel/firmware/qcom/qsee-log"

static bool qsee_log_uses_v2(uint64_t version){
	uint32_t major=(uint32_t)(version>>QSEE_LOG_MAJOR_SHIFT)&
		QSEE_LOG_VERSION_MASK;
	uint32_t minor=(uint32_t)(version>>QSEE_LOG_MINOR_SHIFT)&
		QSEE_LOG_VERSION_MASK;
	return major==QSEE_LOG_DIAG_MAJOR_V9&&
		(minor==QSEE_LOG_DIAG_MINOR_V2||minor==QSEE_LOG_DIAG_MINOR_V21||
		minor==QSEE_LOG_DIAG_MINOR_V22);
}

static size_t qsee_log_used(qsee_log_data*log){
	uint8_t*end;
	if(!log->buffer||!log->size)return 0;
	mem_barrier();
	end=memchr(log->buffer,0,log->size);
	return end?(size_t)(end-(uint8_t*)log->buffer):log->size;
}

static int qsee_log_state_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	qsee_log_data*log=data;
	size_t used;
	int r;
	(void)read;
	mutex_lock_uninterruptible(&log->lock);
	used=qsee_log_used(log);
	if((r=ipcbus_write_map_begin(w))!=0)goto out;
	if((r=ipcbus_write_key(w,"state"))!=0)goto out;
	if((r=ipcbus_write_string(w,log->available?"online":"offline"))!=0)goto out;
	if((r=ipcbus_write_key(w,"ready"))!=0)goto out;
	if((r=ipcbus_write_bool(w,log->available))!=0)goto out;
	if((r=ipcbus_write_key(w,"version"))!=0)goto out;
	if((r=ipcbus_write_int(w,log->version>INT64_MAX?INT64_MAX:(int64_t)log->version))!=0)goto out;
	if((r=ipcbus_write_key(w,"size"))!=0)goto out;
	if((r=ipcbus_write_int(w,log->size))!=0)goto out;
	if((r=ipcbus_write_key(w,"length"))!=0)goto out;
	if((r=ipcbus_write_int(w,used))!=0)goto out;
	if((r=ipcbus_write_key(w,"address"))!=0)goto out;
	if((r=ipcbus_write_int(w,log->dma>INT64_MAX?INT64_MAX:(int64_t)log->dma))!=0)goto out;
	r=ipcbus_write_map_end(w);
out:
	mutex_unlock(&log->lock);
	return r;
}

int qsee_log_stream_init(qsee_log_data*log,const char*path,uint64_t version){
	int r;
	if(unlikely(!log||!path||!path[0]))return EINVAL;
	log->version=version;
	if((r=ipcbus_kchannel_create(path,"Data",&log->data))!=0)goto fail;
	if((r=ipcbus_kchannel_set_perm(log->data,0,0,0444,NULL,0))!=0)goto fail;
	if((r=ipcbus_kproperty_create_lazy(path,"State",IPCBUS_PROP_READONLY,
		0444,NULL,qsee_log_state_read,log,&log->state))!=0)goto fail;
	if((r=ipcbus_kproperty_set_perm(log->state,0,0,0444,NULL,0))!=0)goto fail;
	log->published=true;
	return 0;
fail:
	ipcbus_kchannel_destroy(log->data);
	ipcbus_kproperty_destroy(log->state);
	log->data=NULL;
	log->state=NULL;
	return r;
}

void qsee_log_stream_start(qsee_log_data*log){
	if(!log)return;
	mutex_lock_uninterruptible(&log->lock);
	log->available=true;
	mutex_unlock(&log->lock);
	(void)schedule_delayed_work(&log->poll,0);
}

void qsee_log_stream_stop(qsee_log_data*log){
	if(!log)return;
	mutex_lock_uninterruptible(&log->lock);
	log->available=false;
	mutex_unlock(&log->lock);
	(void)cancel_delayed_work_sync(&log->poll);
}

void qsee_log_stream_destroy(qsee_log_data*log){
	if(!log)return;
	qsee_log_stream_stop(log);
	ipcbus_kchannel_destroy(log->data);
	ipcbus_kproperty_destroy(log->state);
	log->data=NULL;
	log->state=NULL;
	log->published=false;
}

void qsee_log_flush(qsee_log_data*log){
	char*chunk=NULL;
	size_t start,used;
	bool again;
	int r;
	if(!log)return;
	mutex_lock_uninterruptible(&log->lock);
	if(!log->available||!log->buffer||!log->size)goto out;
	if(!log->data||!ipcbus_kchannel_listening(log->data)){
		log->cursor=0;
		log->was_listening=false;
		goto out;
	}
	if(!log->was_listening){
		log->cursor=0;
		log->was_listening=true;
	}
	used=qsee_log_used(log);
	if(used<log->cursor)log->cursor=0;
	start=log->cursor;
	while(start<used){
		size_t count=MIN(used-start,(size_t)QSEE_LOG_CHUNK);
		if(!(chunk=malloc(count)))break;
		memcpy(chunk,(uint8_t*)log->buffer+start,count);
		mem_barrier();
		mutex_unlock(&log->lock);
		ipcbus_writer w;
		const void*value;
		size_t length;
		ipcbus_writer_init(&w,NULL,0);
		r=ipcbus_write_map_begin(&w);
		if(!r)r=ipcbus_write_key(&w,"Data");
		if(!r)r=ipcbus_write_blob(&w,chunk,count);
		if(!r)r=ipcbus_write_map_end(&w);
		if(!r)r=ipcbus_writer_finish(&w,&value,&length);
		if(!r)r=ipcbus_kchannel_send(log->data,value,length);
		ipcbus_writer_fini(&w);
		free(chunk);
		chunk=NULL;
		mutex_lock_uninterruptible(&log->lock);
		if(r)break;
		start+=count;
		log->cursor=start;
		if(!log->available)break;
	}
	out:
	again=log->available;
	mutex_unlock(&log->lock);
	if(again&&log->published)(void)schedule_delayed_work(&log->poll,QSEE_LOG_POLL_MS);
}

static void qsee_log_poll(work_struct*work){
	qsee_log_data*log=container_of(to_delayed_work(work),qsee_log_data,poll);
	qsee_log_flush(log);
}

static int qsee_log_free_probe_resources(qsee_log_data*log){
	int r;
	if(!log)return 0;
	qsee_log_stream_destroy(log);
	if(log->dma_handoff_registered){
		if((r=device_dma_handoff_unregister(&log->handoff))!=0)return r;
		log->dma_handoff_registered=false;
	}
	if(log->bridge_handle){
		if((r=qcom_scm_shm_bridge_delete(log->bridge_handle))!=0)return r;
		log->bridge_handle=0;
	}
	if(log->buffer){
		dma_free_coherent(log->dev,log->size,log->buffer,log->dma);
		log->buffer=NULL,log->dma=UINT64_MAX;
	}
	return 0;
}

static int qsee_log_probe_failure(device *dev, const char *stage, int error)
{
	if (dev && error != EPROBE_DEFER)
		dev_warn(dev, "probe failed at %s: %s", stage, strerror(error));
	return error;
}

static int qsee_log_probe(device *dev)
{
	qsee_log_data *log;
	uint64_t version = 0;
	uint32_t major, minor;
	const char *stage = "driver data";
	int r;

	if (unlikely(!dev))
		return EINVAL;
	log = dev->data;
	if (unlikely(!log))
		return qsee_log_probe_failure(dev, stage, EINVAL);
	memzero(log, sizeof(*log));
	log->dev = dev;
	log->dma = UINT64_MAX;
	mutex_init(&log->lock, "qsee-log");
	INIT_DELAYED_WORK(&log->poll, qsee_log_poll);
	stage = "SCM availability";
	if (!qcom_scm_is_available()) {
		r = EPROBE_DEFER;
		goto fail;
	}
	stage = "QSEE diagnostic version";
	r = qcom_scm_qseecom_get_feature_version(QSEE_LOG_DIAG_FEATURE_ID,
						 &version);
	if (r)
		goto fail;
	log->size = qsee_log_uses_v2(version) ? QSEE_LOG_V2_SIZE :
		QSEE_LOG_LEGACY_SIZE;
	/* The binding has no memory-region or size property: QSEE owns this buffer. */
	stage = "32-bit DMA mask";
	r = dma_set_coherent_mask(dev, UINT32_MAX);
	if (r)
		goto fail;
	stage = "DMA allocation";
	log->buffer = dma_alloc_coherent(dev, log->size, &log->dma);
	if (unlikely(!log->buffer)) {
		r = errno ?: ENOMEM;
		goto fail;
	}
	stage = "DMA address range";
	if (log->dma > UINT32_MAX || log->size - 1U > UINT32_MAX - log->dma) {
		r = ERANGE;
		goto fail;
	}
	memzero(log->buffer, log->size);
	stage = "shared-memory bridge";
	r = qcom_scm_shm_bridge_create_region(log->dma, log->size,
					      &log->bridge_handle);
	if (r)
		goto fail;
	stage = "ipcbus publication";
	r = qsee_log_stream_init(log, QSEE_LOG_PATH, version);
	if (r)
		goto fail;
	/*
	 * Once registered, QSEE writes the buffer for as long as it runs, also
	 * after this OS hands the machine over: the next one must not reuse it.
	 * Both happen first, since the registration itself cannot be undone.
	 */
	stage = "kexec reservation";
	r = kexec_reserve_physical(log->dma, log->size);
	if (r)
		goto fail;
	stage = "DMA handoff";
	r = device_dma_handoff_register(&log->handoff, dev, NULL);
	if (r)
		goto fail;
	log->dma_handoff_registered = true;
	stage = "QSEE log registration";
	r = qcom_scm_qseecom_register_log_buf(log->dma, log->size);
	if (r)
		goto fail;
	log->secure_registered = true;
	qsee_log_stream_start(log);
	major = (uint32_t)(version >> QSEE_LOG_MAJOR_SHIFT) & QSEE_LOG_VERSION_MASK;
	minor = (uint32_t)(version >> QSEE_LOG_MINOR_SHIFT) & QSEE_LOG_VERSION_MASK;
	dev_info(dev,
		 "registered %zu-byte QSEE log at %#"FMT_H64
		 ", diagnostic version %u.%u (%s)",
		 log->size, log->dma, major, minor, QSEE_LOG_PATH);
	return 0;
fail:
	if (qsee_log_free_probe_resources(log) != 0)
		dev->remove_pending = true;
	return qsee_log_probe_failure(dev, stage, r);
}

static int qsee_log_remove(device*dev){
	qsee_log_data*log=dev?dev->data:NULL;
	if(!log)return 0;
	/* QSEE exposes no unregister command and may still write the DMA buffer. */
	if(log->secure_registered)return EBUSY;
	return qsee_log_free_probe_resources(log);
}

static const of_match qsee_log_matches[]={
	{"qcom,qsee-log",NULL},{NULL,NULL},
};

static driver qsee_log_driver={
	.id="qcom-qsee-log",
	.name="Qualcomm QSEE raw log buffer",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qsee_log_data),
	.probe=qsee_log_probe,
	.remove=qsee_log_remove,
	.of=(of_match*)qsee_log_matches,
};

REGISTER_DRIVER(qsee_log_driver);
