// SPDX-License-Identifier: GPL-2.0-only
/*
 * In-kernel Qualcomm RMTFS QMI service (Service ID 14).
 *
 * Serves remoteproc storage partitions read-only from GPT block partitions
 * with an in-RAM copy-on-write shadow buffer so writes never mutate flash.
 */

#define TAG "qcom-rmtfs-svc"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/soc/qcom/qmi.h>
#include<kernel/task/sync.h>
#include<platform.h>
#include"rmtfs-mem.h"

#define RMTFS_QMI_VERSION 1U
#define RMTFS_QMI_INSTANCE 0U
#define RMTFS_SECTOR_SIZE 512U
#define RMTFS_MAX_PATH 255U
#define RMTFS_MAX_IOVEC 255U
#define RMTFS_MAX_CALLERS 16U
#define RMTFS_MAX_SHADOW_SIZE (8U*1024U*1024U)
#define RMTFS_QMI_MAX_MSG 4096U

#define QMI_RMTFS_OPEN_REQ 0x01U
#define QMI_RMTFS_CLOSE_REQ 0x02U
#define QMI_RMTFS_RW_IOVEC_REQ 0x03U
#define QMI_RMTFS_ALLOC_BUFF_REQ 0x04U
#define QMI_RMTFS_GET_DEV_ERROR_REQ 0x05U
#define QMI_RMTFS_FORCE_SYNC_REQ 0x06U
#define QMI_RMTFS_OPEN_GLOBAL_REQ 0x07U

struct rmtfs_open_req{
	char path[RMTFS_MAX_PATH+1];
};

struct rmtfs_open_resp{
	qmi_response_type_v01 resp;
	uint8_t caller_id_valid;
	uint32_t caller_id;
};

struct rmtfs_close_req{
	uint32_t caller_id;
};

struct rmtfs_close_resp{
	qmi_response_type_v01 resp;
};

struct rmtfs_iovec_entry{
	uint32_t sector_addr;
	uint32_t data_phy_addr;
	uint32_t num_sector;
};

struct rmtfs_rw_iovec_req{
	uint32_t caller_id;
	uint8_t direction;
	uint32_t iovec_len;
	struct rmtfs_iovec_entry iovec[RMTFS_MAX_IOVEC];
	uint8_t is_force_sync;
};

struct rmtfs_rw_iovec_resp{
	qmi_response_type_v01 resp;
};

struct rmtfs_alloc_buff_req{
	uint32_t caller_id;
	uint32_t buff_size;
};

struct rmtfs_alloc_buff_resp{
	qmi_response_type_v01 resp;
	uint8_t buff_address_valid;
	uint64_t buff_address;
};

struct rmtfs_get_dev_error_req{
	uint32_t caller_id;
};

struct rmtfs_get_dev_error_resp{
	qmi_response_type_v01 resp;
	uint8_t status_valid;
	uint8_t status;
};

struct rmtfs_force_sync_req{
	uint32_t caller_id_len;
	uint32_t caller_id[RMTFS_MAX_CALLERS];
};

struct rmtfs_force_sync_resp{
	qmi_response_type_v01 resp;
};

static const qmi_elem_info rmtfs_open_req_ei[]={
	{
		.data_type=QMI_STRING,.elem_len=RMTFS_MAX_PATH+1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_open_req,path),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_open_resp_ei[]={
	{
		.data_type=QMI_STRUCT,.elem_len=1,.elem_size=sizeof(qmi_response_type_v01),
		.array_type=NO_ARRAY,.tlv_type=0x02,
		.offset=offsetof(struct rmtfs_open_resp,resp),
		.ei_array=qmi_response_type_v01_ei,
	},
	{
		.data_type=QMI_OPT_FLAG,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x10,
		.offset=offsetof(struct rmtfs_open_resp,caller_id_valid),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0x10,
		.offset=offsetof(struct rmtfs_open_resp,caller_id),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_close_req_ei[]={
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_close_req,caller_id),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_resp_only_ei[]={
	{
		.data_type=QMI_STRUCT,.elem_len=1,.elem_size=sizeof(qmi_response_type_v01),
		.array_type=NO_ARRAY,.tlv_type=0x02,
		.offset=0,.ei_array=qmi_response_type_v01_ei,
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_iovec_entry_ei[]={
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0,
		.offset=offsetof(struct rmtfs_iovec_entry,sector_addr),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0,
		.offset=offsetof(struct rmtfs_iovec_entry,data_phy_addr),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0,
		.offset=offsetof(struct rmtfs_iovec_entry,num_sector),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_rw_iovec_req_ei[]={
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_rw_iovec_req,caller_id),
	},
	{
		.data_type=QMI_UNSIGNED_1_BYTE,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x02,
		.offset=offsetof(struct rmtfs_rw_iovec_req,direction),
	},
	{
		.data_type=QMI_DATA_LEN,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x03,
		.offset=offsetof(struct rmtfs_rw_iovec_req,iovec_len),
	},
	{
		.data_type=QMI_STRUCT,.elem_len=RMTFS_MAX_IOVEC,
		.elem_size=sizeof(struct rmtfs_iovec_entry),
		.array_type=VAR_LEN_ARRAY,.tlv_type=0x03,
		.offset=offsetof(struct rmtfs_rw_iovec_req,iovec),
		.ei_array=rmtfs_iovec_entry_ei,
	},
	{
		.data_type=QMI_UNSIGNED_1_BYTE,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x04,
		.offset=offsetof(struct rmtfs_rw_iovec_req,is_force_sync),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_alloc_buff_req_ei[]={
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_alloc_buff_req,caller_id),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0x02,
		.offset=offsetof(struct rmtfs_alloc_buff_req,buff_size),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_alloc_buff_resp_ei[]={
	{
		.data_type=QMI_STRUCT,.elem_len=1,.elem_size=sizeof(qmi_response_type_v01),
		.array_type=NO_ARRAY,.tlv_type=0x02,
		.offset=offsetof(struct rmtfs_alloc_buff_resp,resp),
		.ei_array=qmi_response_type_v01_ei,
	},
	{
		.data_type=QMI_OPT_FLAG,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x10,
		.offset=offsetof(struct rmtfs_alloc_buff_resp,buff_address_valid),
	},
	{
		.data_type=QMI_UNSIGNED_8_BYTE,.elem_len=1,.elem_size=8,
		.array_type=NO_ARRAY,.tlv_type=0x10,
		.offset=offsetof(struct rmtfs_alloc_buff_resp,buff_address),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_get_dev_error_req_ei[]={
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=1,.elem_size=4,
		.array_type=NO_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_get_dev_error_req,caller_id),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_get_dev_error_resp_ei[]={
	{
		.data_type=QMI_STRUCT,.elem_len=1,.elem_size=sizeof(qmi_response_type_v01),
		.array_type=NO_ARRAY,.tlv_type=0x02,
		.offset=offsetof(struct rmtfs_get_dev_error_resp,resp),
		.ei_array=qmi_response_type_v01_ei,
	},
	{
		.data_type=QMI_OPT_FLAG,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x10,
		.offset=offsetof(struct rmtfs_get_dev_error_resp,status_valid),
	},
	{
		.data_type=QMI_UNSIGNED_1_BYTE,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x10,
		.offset=offsetof(struct rmtfs_get_dev_error_resp,status),
	},
	{.data_type=QMI_EOTI},
};

static const qmi_elem_info rmtfs_force_sync_req_ei[]={
	{
		.data_type=QMI_DATA_LEN,.elem_len=1,.elem_size=1,
		.array_type=NO_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_force_sync_req,caller_id_len),
	},
	{
		.data_type=QMI_UNSIGNED_4_BYTE,.elem_len=RMTFS_MAX_CALLERS,.elem_size=4,
		.array_type=VAR_LEN_ARRAY,.tlv_type=0x01,
		.offset=offsetof(struct rmtfs_force_sync_req,caller_id),
	},
	{.data_type=QMI_EOTI},
};

struct rmtfs_backing{
	const char*rmtfs_path;
	const char*partlabel;
	uint8_t*shadow;
	size_t size;
	bool loaded;
};

static struct rmtfs_backing rmtfs_partitions[]={
	{"/boot/modem_fs1","modemst1",NULL,0,false},
	{"/boot/modem_fs2","modemst2",NULL,0,false},
	{"/boot/modem_fsg","fsg",NULL,0,false},
	{"/boot/modem_fsc","fsc",NULL,0,false},
};

struct rmtfs_handle{
	bool in_use;
	bool owner_valid;
	qrtr_address owner;
	struct rmtfs_backing*backing;
};

static mutex rmtfs_svc_lock=mutex_initiator("qcom-rmtfs-svc");
static qcom_rmtfs_mem*rmtfs_svc_mem;
static qmi_handle*rmtfs_svc_qmi;
static struct rmtfs_handle rmtfs_handles[RMTFS_MAX_CALLERS];

static bool rmtfs_handle_owned(uint32_t caller_id,const qrtr_address*source){
	struct rmtfs_handle*handle;
	if(!source||caller_id<1U||caller_id>RMTFS_MAX_CALLERS)return false;
	handle=&rmtfs_handles[caller_id-1U];
	return handle->in_use&&handle->owner_valid&&
		handle->owner.node==source->node&&handle->owner.port==source->port;
}

static int rmtfs_load_partition(struct rmtfs_backing*b){
	char devpath[128];
	file*fo=NULL;
	size_t size=0,done=0;
	uint8_t*buf;
	int r;
	if(b->loaded)return 0;
	snprintf(devpath,sizeof(devpath),"/dev/block/by-name/%s",b->partlabel);
	if((r=file_open(NULL,&fo,devpath,FILE_READ))){
		log_warn("cannot open %s for %s: %s",devpath,b->rmtfs_path,strerror(r));
		return r;
	}
	if((r=file_get_size(fo,&size))||!size){
		file_unref(fo);
		return r?r:ENODEV;
	}
	if(size>RMTFS_MAX_SHADOW_SIZE){
		file_unref(fo);
		return EFBIG;
	}
	buf=malloc(size);
	if(!buf){
		file_unref(fo);
		return ENOMEM;
	}
	while(done<size){
		size_t chunk=0;
		r=file_read(fo,buf+done,size-done,&chunk);
		if(r||!chunk)break;
		done+=chunk;
	}
	file_unref(fo);
	if(done<size){
		free(buf);
		return r?r:EIO;
	}
	b->shadow=buf;
	b->size=size;
	b->loaded=true;
	log_info("loaded %s (%zu bytes, RAM-shadowed) for %s",
		devpath,b->size,b->rmtfs_path);
	return 0;
}

static struct rmtfs_backing*rmtfs_find_backing(const char*path){
	for(size_t i=0;i<ARRAY_SIZE(rmtfs_partitions);i++)
		if(!strcmp(rmtfs_partitions[i].rmtfs_path,path))
			return &rmtfs_partitions[i];
	return NULL;
}

static void rmtfs_handle_open(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	unsigned msg_id,const void*data,size_t len
){
	struct rmtfs_open_req*req=zalloc(sizeof(*req));
	struct rmtfs_open_resp rsp={0};
	struct rmtfs_backing*b;
	int r;
	if(!req)return;
	if((r=qmi_decode_message(data,len,rmtfs_open_req_ei,req))){
		log_warn("open decode failed: %s",strerror(r));
		free(req);
		return;
	}
	log_debug("open '%s' from %u:%u",req->path,source->node,source->port);
	mutex_lock_uninterruptible(&rmtfs_svc_lock);
	b=rmtfs_find_backing(req->path);
	if(!b||rmtfs_load_partition(b)){
		rsp.resp.result=QMI_RESULT_FAILURE_V01;
		rsp.resp.error=1;
	}else{
		uint32_t cid=0;
		for(uint32_t i=0;i<RMTFS_MAX_CALLERS;i++){
			if(!rmtfs_handles[i].in_use){
				rmtfs_handles[i].in_use=true;
				rmtfs_handles[i].owner_valid=true;
				rmtfs_handles[i].owner=*source;
				rmtfs_handles[i].backing=b;
				cid=i+1U;
				break;
			}
		}
		if(cid){
			rsp.resp.result=QMI_RESULT_SUCCESS_V01;
			rsp.caller_id_valid=1;
			rsp.caller_id=cid;
		}else{
			rsp.resp.result=QMI_RESULT_FAILURE_V01;
			rsp.resp.error=1;
		}
	}
	mutex_unlock(&rmtfs_svc_lock);
	(void)qmi_send_response(qmi,source,txn_id,msg_id,64,rmtfs_open_resp_ei,&rsp);
	free(req);
}

static void rmtfs_handle_close(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct rmtfs_close_req req={0};
	struct rmtfs_close_resp rsp={0};
	if(qmi_decode_message(data,len,rmtfs_close_req_ei,&req)){
		rsp.resp.result=QMI_RESULT_FAILURE_V01;
		rsp.resp.error=1;
	}else{
		mutex_lock_uninterruptible(&rmtfs_svc_lock);
		if(rmtfs_handle_owned(req.caller_id,source))
			rmtfs_handles[req.caller_id-1U]=(struct rmtfs_handle){0};
		else rsp.resp.result=QMI_RESULT_FAILURE_V01,rsp.resp.error=1;
		mutex_unlock(&rmtfs_svc_lock);
	}
	(void)qmi_send_response(qmi,source,txn_id,QMI_RMTFS_CLOSE_REQ,
		32,rmtfs_resp_only_ei,&rsp);
}

static void rmtfs_handle_alloc_buff(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct rmtfs_alloc_buff_req req={0};
	struct rmtfs_alloc_buff_resp rsp={0};
	if(qmi_decode_message(data,len,rmtfs_alloc_buff_req_ei,&req)){
		rsp.resp.result=QMI_RESULT_FAILURE_V01;
		rsp.resp.error=1;
	}else{
		mutex_lock_uninterruptible(&rmtfs_svc_lock);
		if(rmtfs_svc_mem&&rmtfs_svc_mem->ready&&
			rmtfs_handle_owned(req.caller_id,source)&&
			req.buff_size<=rmtfs_svc_mem->size&&
			rmtfs_lend(rmtfs_svc_mem,source->node)){
			rsp.resp.result=QMI_RESULT_SUCCESS_V01;
			rsp.buff_address_valid=1;
			rsp.buff_address=rmtfs_svc_mem->physical;
			log_debug("alloc_buff cid=%u size=%u -> 0x%"FMT_H64,
				req.caller_id,req.buff_size,rsp.buff_address);
		}else{
			rsp.resp.result=QMI_RESULT_FAILURE_V01;
			rsp.resp.error=1;
			log_warn("alloc_buff failed cid=%u size=%u",req.caller_id,req.buff_size);
		}
		mutex_unlock(&rmtfs_svc_lock);
	}
	(void)qmi_send_response(qmi,source,txn_id,QMI_RMTFS_ALLOC_BUFF_REQ,
		64,rmtfs_alloc_buff_resp_ei,&rsp);
}

static void rmtfs_handle_rw_iovec(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct rmtfs_rw_iovec_req*req=zalloc(sizeof(*req));
	struct rmtfs_rw_iovec_resp rsp={0};
	int r;
	if(!req)return;
	if((r=qmi_decode_message(data,len,rmtfs_rw_iovec_req_ei,req))){
		log_warn("rw_iovec decode failed: %s",strerror(r));
		rsp.resp.result=QMI_RESULT_FAILURE_V01;
		rsp.resp.error=1;
		goto send;
	}
	mutex_lock_uninterruptible(&rmtfs_svc_lock);
	if(!rmtfs_svc_mem||!rmtfs_svc_mem->ready||!rmtfs_svc_mem->base||
		!rmtfs_handle_owned(req->caller_id,source)){
		rsp.resp.result=QMI_RESULT_FAILURE_V01;
		rsp.resp.error=1;
		mutex_unlock(&rmtfs_svc_lock);
		goto send;
	}
	struct rmtfs_backing*b=rmtfs_handles[req->caller_id-1U].backing;
	uint8_t*shared=rmtfs_svc_mem->base;
	uint64_t phys=rmtfs_svc_mem->physical;
	size_t mem_size=rmtfs_svc_mem->size;
	mem_barrier();
	for(uint32_t i=0;i<req->iovec_len;i++){
		uint64_t foff=(uint64_t)req->iovec[i].sector_addr*RMTFS_SECTOR_SIZE;
		uint64_t nbytes=(uint64_t)req->iovec[i].num_sector*RMTFS_SECTOR_SIZE;
		uint64_t addr=req->iovec[i].data_phy_addr;
		uint64_t moff;
		if(addr>=phys&&addr<phys+mem_size)moff=addr-phys;
		else if(addr<mem_size)moff=addr;
		else{
			log_warn("rw_iovec bad addr 0x%"FMT_H64" (base 0x%"FMT_H64")",addr,phys);
			rsp.resp.result=QMI_RESULT_FAILURE_V01;
			rsp.resp.error=1;
			break;
		}
		if(nbytes>mem_size-moff||foff>b->size||nbytes>b->size-foff){
			log_warn("rw_iovec range overflow foff=%"FMT_U64" n=%"FMT_U64" size=%zu",
				foff,nbytes,b->size);
			rsp.resp.result=QMI_RESULT_FAILURE_V01;
			rsp.resp.error=1;
			break;
		}
		if(req->direction==0)memcpy(shared+moff,b->shadow+foff,(size_t)nbytes);
		else memcpy(b->shadow+foff,shared+moff,(size_t)nbytes);
	}
	mem_barrier();
	mutex_unlock(&rmtfs_svc_lock);
send:
	(void)qmi_send_response(qmi,source,txn_id,QMI_RMTFS_RW_IOVEC_REQ,
		32,rmtfs_resp_only_ei,&rsp);
	free(req);
}

static void rmtfs_handle_get_dev_error(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct rmtfs_get_dev_error_req req={0};
	struct rmtfs_get_dev_error_resp rsp={
		.resp={.result=QMI_RESULT_SUCCESS_V01,.error=QMI_ERR_NONE_V01},
		.status_valid=1,
		.status=0,
	};
	if(qmi_decode_message(data,len,rmtfs_get_dev_error_req_ei,&req))
		rsp.resp.result=QMI_RESULT_FAILURE_V01,rsp.resp.error=1;
	else{
		mutex_lock_uninterruptible(&rmtfs_svc_lock);
		if(!rmtfs_handle_owned(req.caller_id,source))
			rsp.resp.result=QMI_RESULT_FAILURE_V01,rsp.resp.error=1;
		mutex_unlock(&rmtfs_svc_lock);
	}
	(void)qmi_send_response(qmi,source,txn_id,QMI_RMTFS_GET_DEV_ERROR_REQ,
		32,rmtfs_get_dev_error_resp_ei,&rsp);
}

static void rmtfs_handle_force_sync(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	const void*data,size_t len
){
	struct rmtfs_force_sync_req req={0};
	struct rmtfs_force_sync_resp rsp={0};
	if(qmi_decode_message(data,len,rmtfs_force_sync_req_ei,&req))
		rsp.resp.result=QMI_RESULT_FAILURE_V01,rsp.resp.error=1;
	else{
		mutex_lock_uninterruptible(&rmtfs_svc_lock);
		for(uint32_t i=0;i<req.caller_id_len;i++)
			if(!rmtfs_handle_owned(req.caller_id[i],source)){
				rsp.resp.result=QMI_RESULT_FAILURE_V01;
				rsp.resp.error=1;
				break;
			}
		mutex_unlock(&rmtfs_svc_lock);
	}
	(void)qmi_send_response(qmi,source,txn_id,QMI_RMTFS_FORCE_SYNC_REQ,
		32,rmtfs_resp_only_ei,&rsp);
}

static void rmtfs_qmi_request(
	qmi_handle*qmi,const qrtr_address*source,uint16_t txn_id,
	unsigned msg_id,const void*data,size_t len,void*priv
){
	(void)priv;
	switch(msg_id){
	case QMI_RMTFS_OPEN_REQ:
	case QMI_RMTFS_OPEN_GLOBAL_REQ:
		rmtfs_handle_open(qmi,source,txn_id,msg_id,data,len);
		break;
	case QMI_RMTFS_CLOSE_REQ:
		rmtfs_handle_close(qmi,source,txn_id,data,len);
		break;
	case QMI_RMTFS_RW_IOVEC_REQ:
		rmtfs_handle_rw_iovec(qmi,source,txn_id,data,len);
		break;
	case QMI_RMTFS_ALLOC_BUFF_REQ:
		rmtfs_handle_alloc_buff(qmi,source,txn_id,data,len);
		break;
	case QMI_RMTFS_GET_DEV_ERROR_REQ:
		rmtfs_handle_get_dev_error(qmi,source,txn_id,data,len);
		break;
	case QMI_RMTFS_FORCE_SYNC_REQ:
		rmtfs_handle_force_sync(qmi,source,txn_id,data,len);
		break;
	default:
		log_warn("unhandled RMTFS msg_id=%#x len=%zu from %u:%u",
			msg_id,len,source->node,source->port);
		break;
	}
}

static void rmtfs_qmi_peer_down(void*priv,uint32_t node){
	qcom_rmtfs_mem*mem=priv;
	unsigned released=0;
	mutex_lock_uninterruptible(&rmtfs_svc_lock);
	if(rmtfs_svc_mem==mem){
		rmtfs_lend_end(mem,node);
		for(size_t i=0;i<ARRAY_SIZE(rmtfs_handles);i++)
			if(rmtfs_handles[i].in_use&&rmtfs_handles[i].owner.node==node){
				rmtfs_handles[i]=(struct rmtfs_handle){0};
				released++;
			}
	}
	mutex_unlock(&rmtfs_svc_lock);
	if(released)log_debug("released %u RMTFS handles after modem node %u went offline",released,node);
}

int rmtfs_service_hold(qcom_rmtfs_mem*mem){
	int r=0;
	/* Whoever holds the lock may already be frozen for the handoff. */
	if(mutex_trylock(&rmtfs_svc_lock))return EBUSY;
	if(mem->lent)r=EBUSY;
	else __atomic_store_n(&mem->ready,false,__ATOMIC_RELEASE);
	mutex_unlock(&rmtfs_svc_lock);
	return r;
}

int rmtfs_service_register(qcom_rmtfs_mem*mem){
	qmi_handle*qmi;
	int r=0;
	if(!mem)return EINVAL;
	mutex_lock_uninterruptible(&rmtfs_svc_lock);
	if(rmtfs_svc_mem){
		mutex_unlock(&rmtfs_svc_lock);
		return 0;
	}
	rmtfs_svc_mem=mem;
	if((r=qmi_handle_init(&rmtfs_svc_qmi,RMTFS_QMI_MAX_MSG,NULL,NULL)))goto fail;
	if((r=qmi_handle_set_peer_down(rmtfs_svc_qmi,rmtfs_qmi_peer_down,mem)))goto fail;
	if((r=qmi_handle_set_request_handler(rmtfs_svc_qmi,rmtfs_qmi_request,NULL)))goto fail;
	if((r=qmi_add_server(rmtfs_svc_qmi,QMI_SERVICE_ID_RMTFS,
		RMTFS_QMI_VERSION,RMTFS_QMI_INSTANCE)))goto fail;
	mutex_unlock(&rmtfs_svc_lock);
	log_info("Qualcomm RMTFS QMI service registered (client %u, 0x%"FMT_H64")",
		mem->client_id,mem->physical);
	return 0;
fail:
	qmi=rmtfs_svc_qmi;
	rmtfs_svc_qmi=NULL;
	rmtfs_svc_mem=NULL;
	memset(rmtfs_handles,0,sizeof(rmtfs_handles));
	mutex_unlock(&rmtfs_svc_lock);
	/* The release waits for callbacks that take the service lock. */
	if(qmi)qmi_handle_release(qmi);
	log_warn("failed to register RMTFS QMI service: %s",strerror(r));
	return r;
}

void rmtfs_service_unregister(qcom_rmtfs_mem*mem){
	qmi_handle*qmi=NULL;
	mutex_lock_uninterruptible(&rmtfs_svc_lock);
	if(rmtfs_svc_mem==mem){
		qmi=rmtfs_svc_qmi;
		rmtfs_svc_qmi=NULL;
		rmtfs_svc_mem=NULL;
		memset(rmtfs_handles,0,sizeof(rmtfs_handles));
	}
	mutex_unlock(&rmtfs_svc_lock);
	if(qmi)qmi_handle_release(qmi);
}
