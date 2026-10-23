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
#include<sys/stat.h>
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
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/task/poll.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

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
#define QSEE_LOG_CHAR_MAJOR        244U

typedef struct qsee_log_data{
	device*dev;
	void*buffer;
	dma_addr_t dma;
	size_t size;
	uint64_t bridge_handle;
	device_dma_handoff handoff;
	mutex lock;
	unsigned open_count;
	bool dma_handoff_registered;
	bool published;
	bool available;
	bool secure_registered;
}qsee_log_data;

typedef struct qsee_log_file{
	qsee_log_data*log;
	size_t position;
}qsee_log_file;

static bool qsee_log_uses_v2(uint64_t version){
	uint32_t major=(uint32_t)(version>>QSEE_LOG_MAJOR_SHIFT)&
		QSEE_LOG_VERSION_MASK;
	uint32_t minor=(uint32_t)(version>>QSEE_LOG_MINOR_SHIFT)&
		QSEE_LOG_VERSION_MASK;
	return major==QSEE_LOG_DIAG_MAJOR_V9&&
		(minor==QSEE_LOG_DIAG_MINOR_V2||minor==QSEE_LOG_DIAG_MINOR_V21||
		minor==QSEE_LOG_DIAG_MINOR_V22);
}

static int qsee_log_open(file*fo,void*argument){
	qsee_log_data*log=argument;
	qsee_log_file*opened;
	if(unlikely(!fo||!log))RET(EINVAL);
	if(unlikely(!(opened=zalloc(sizeof(*opened)))))RET(ENOMEM);
	mutex_lock(&log->lock);
	if(!log->available){
		mutex_unlock(&log->lock);
		free(opened);
		RET(ENODEV);
	}
	log->open_count++;
	opened->log=log;
	fo->private=opened;
	mutex_unlock(&log->lock);
	return 0;
}

static int qsee_log_close(file*fo){
	qsee_log_file*opened=fo?fo->private:NULL;
	if(!opened)return 0;
	fo->private=NULL;
	mutex_lock(&opened->log->lock);
	assert(opened->log->open_count>0);
	opened->log->open_count--;
	mutex_unlock(&opened->log->lock);
	free(opened);
	return 0;
}

static int qsee_log_read(file*fo,void*buffer,size_t length,size_t*done){
	qsee_log_file*opened=fo?fo->private:NULL;
	qsee_log_data*log=opened?opened->log:NULL;
	size_t copy;
	if(unlikely(!done||(!buffer&&length)))RET(EINVAL);
	*done=0;
	if(unlikely(!log))RET(EBADF);
	mutex_lock(&log->lock);
	if(!log->available){
		mutex_unlock(&log->lock);
		RET(ENODEV);
	}
	if(opened->position>=log->size){
		mutex_unlock(&log->lock);
		return 0;
	}
	copy=MIN(length,log->size-opened->position);
	/* Secure world updates this coherent buffer asynchronously. */
	mem_barrier();
	memcpy(buffer,(uint8_t*)log->buffer+opened->position,copy);
	mem_barrier();
	opened->position+=copy,*done=copy;
	mutex_unlock(&log->lock);
	return 0;
}

static int qsee_log_set_pos(file*fo,off_t position){
	qsee_log_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||position<0||(uint64_t)position>opened->log->size))
		RET(EINVAL);
	mutex_lock(&opened->log->lock);
	opened->position=(size_t)position;
	mutex_unlock(&opened->log->lock);
	return 0;
}

static int qsee_log_get_pos(file*fo,off_t*position){
	qsee_log_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!position))RET(EINVAL);
	mutex_lock(&opened->log->lock);
	*position=(off_t)opened->position;
	mutex_unlock(&opened->log->lock);
	return 0;
}

static int qsee_log_get_size(file*fo,size_t*size){
	qsee_log_file*opened=fo?fo->private:NULL;
	if(unlikely(!opened||!size))RET(EINVAL);
	*size=opened->log->size;
	return 0;
}

static uint32_t qsee_log_poll(file*fo,poll_table*table){
	qsee_log_file*opened=fo?fo->private:NULL;
	qsee_log_data*log=opened?opened->log:NULL;
	uint32_t events;
	(void)table;
	if(!log)return POLLNVAL;
	mutex_lock(&log->lock);
	if(!log->available)events=POLLHUP|POLLERR;
	else events=opened->position<log->size?POLLIN|POLLRDNORM:0;
	mutex_unlock(&log->lock);
	return events;
}

static const file_operations qsee_log_fops={
	.open=qsee_log_open,
	.close=qsee_log_close,
	.read=qsee_log_read,
	.poll=qsee_log_poll,
	.set_pos=qsee_log_set_pos,
	.get_pos=qsee_log_get_pos,
	.get_size=qsee_log_get_size,
};

static int qsee_log_unpublish(qsee_log_data*log){
	int r;
	if(!log||!log->published)return 0;
	if((r=devfs_unregister("qsee-log",FILE_CHAR,makedev(QSEE_LOG_CHAR_MAJOR,0)))!=0)return r;
	log->published=false;
	return 0;
}

static int qsee_log_free_probe_resources(qsee_log_data*log){
	int r;
	if(!log)return 0;
	mutex_lock(&log->lock);
	log->available=false;
	mutex_unlock(&log->lock);
	if((r=qsee_log_unpublish(log))!=0)return r;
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

static int qsee_log_probe(device*dev){
	qsee_log_data*log;
	uint64_t version=0;
	uint32_t major,minor;
	int r;
	if(unlikely(!dev||!(log=dev->data)))RET(EINVAL);
	memzero(log,sizeof(*log));
	log->dev=dev,log->dma=UINT64_MAX;
	mutex_init(&log->lock,"qsee-log");
	if(!qcom_scm_is_available())return EPROBE_DEFER;
	if((r=qcom_scm_qseecom_get_feature_version(
	QSEE_LOG_DIAG_FEATURE_ID,&version))!=0)return r;
	log->size=qsee_log_uses_v2(version)?QSEE_LOG_V2_SIZE:
		QSEE_LOG_LEGACY_SIZE;
	/* QSEE takes a 32-bit buffer address. */
	if((r=dma_set_coherent_mask(dev,UINT32_MAX))!=0)return r;
	if(unlikely(!(log->buffer=dma_alloc_coherent(dev,log->size,&log->dma))))
		return errno?:ENOMEM;
	if(log->dma>UINT32_MAX||log->size-1U>UINT32_MAX-log->dma){
		r=ERANGE;
		goto fail;
	}
	memzero(log->buffer,log->size);
	if((r=qcom_scm_shm_bridge_create_region(log->dma,log->size,&log->bridge_handle))!=0)goto fail;
	if((r=devfs_register("qsee-log",FILE_CHAR,makedev(QSEE_LOG_CHAR_MAJOR,0),S_IRUSR,&qsee_log_fops,log))!=0)
		goto fail;
	log->published=true;
	/*
	 * Once registered, QSEE writes the buffer for as long as it runs, also
	 * after this OS hands the machine over: the next one must not reuse it.
	 * Both happen first, since the registration itself cannot be undone.
	 */
	if((r=kexec_reserve_physical(log->dma,log->size))!=0)goto fail;
	if((r=device_dma_handoff_register(&log->handoff,dev,NULL))!=0)goto fail;
	log->dma_handoff_registered=true;
	if((r=qcom_scm_qseecom_register_log_buf(log->dma,log->size))!=0)
		goto fail;
	mutex_lock(&log->lock);
	log->secure_registered=true,log->available=true;
	mutex_unlock(&log->lock);
	major=(uint32_t)(version>>QSEE_LOG_MAJOR_SHIFT)&QSEE_LOG_VERSION_MASK;
	minor=(uint32_t)(version>>QSEE_LOG_MINOR_SHIFT)&QSEE_LOG_VERSION_MASK;
	dev_info(dev,"registered %zu-byte QSEE log at %#"FMT_H64", diagnostic version %u.%u (/dev/qsee-log)",log->size,log->dma,major,minor);
	return 0;
fail:
	if(qsee_log_free_probe_resources(log)!=0)dev->remove_pending=true;
	return r;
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
