/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-qtee"
#include"qcom-qtee.h"
#include"qcom-qtee-ram.h"
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>

int qcom_qtee_session_open(qcom_qtee_session*session,const qcom_qtee_ops*ops,void*data){
	int r,cleanup;
	if(!session||!ops||!ops->alloc||!ops->free||!ops->call)return EINVAL;
	*session=(qcom_qtee_session){.ops=ops,.data=data};
	if((r=ops->alloc(data,&session->in))!=0)return r;
	if((r=ops->alloc(data,&session->out))!=0){
		cleanup=ops->free(data,&session->in);
		return cleanup?:r;
	}
	return 0;
}

int qcom_qtee_session_close(qcom_qtee_session*session){
	int r,other;
	if(!session||!session->ops)return EINVAL;
	if(session->poisoned)return EBUSY;
	r=session->out.data?session->ops->free(session->data,&session->out):0;
	other=session->in.data?session->ops->free(session->data,&session->in):0;
	return r?:other;
}

static int session_call(qcom_qtee_session*session,const qcom_scm_desc*desc,qcom_scm_res*response){
	memset(response,0,sizeof(*response));
	session->object_valid=false;
	session->scm_error=session->ops->call(session->data,desc,response);
	session->response_type=response->result[0];
	return session->scm_error;
}

int qcom_qtee_invoke(qcom_qtee_session*session,uint32_t object,uint32_t op,qcom_qtee_arg*args,uint32_t counts,int32_t*result){
	qcom_scm_desc desc={
		.owner=50,.svc=6,.cmd=2,
		.arginfo=QCOM_SCM_ARGS(4,QCOM_SCM_RW,QCOM_SCM_VAL,QCOM_SCM_RW,QCOM_SCM_VAL),
	};
	qcom_scm_res response;
	int r;
	if(!session||!session->ops||!session->in.data||!session->out.data||session->out.size<16||!result)return EINVAL;
	session->shared_quiesced=false;
	if(session->poisoned)return EIO;
	if(session->stopped)return ECANCELED;
	session->object_valid=false;
	*result=QCOM_QTEE_UNAVAILABLE;
	r=session->pool?qcom_qtee_pool_encode(session->pool,session->in.data,session->in.size,object,op,args,counts):
		qcom_qtee_encode(session->in.data,session->in.size,object,op,args,counts);
	if(r)return r;
	memset(session->out.data,0,session->out.size);
	desc.args[0]=session->in.address,desc.args[1]=session->in.size;
	desc.args[2]=session->out.address,desc.args[3]=session->out.size;
	for(;;){
		r=session_call(session,&desc,&response);
		if(r){
			if(session->refuse_listeners||(r!=ENOTSUP&&r!=EPROBE_DEFER))
				session->poisoned=true;
			return r;
		}
		if(!response.result[0]){
			/* A terminal reply releases the shared request and response. */
			session->shared_quiesced=true;
			if(session->pool&&(r=qcom_qtee_pool_receive(session->pool,session->out.data,session->out.size,false))!=0){
				session->poisoned=true;
				return r;
			}
			*result=(int32_t)response.result[1];
			session->object_result=*result;
			session->object_valid=true;
			if(*result)return 0;
			r=qcom_qtee_decode(session->in.data,session->in.size,object,op,args,counts);
			if(r)session->poisoned=true;
			return r;
		}
		if(response.result[0]==3)log_debug("callback object=%#x operation=%#x counts=%#x dispatch=%u",
			qcom_qtee_read32((uint8_t*)session->out.data+4),qcom_qtee_read32((uint8_t*)session->out.data+8),
			qcom_qtee_read32((uint8_t*)session->out.data+12),!!session->pool);
		if(response.result[0]!=3||session->stopped||session->callback_replies>=8||(session->pool&&session->callbacks>=256)){
			log_error("refused listener response type=%llu; retaining shared buffers",(unsigned long long)response.result[0]);
			session->poisoned=true;
			return ENOTSUP;
		}
		if(session->pool){
			r=qcom_qtee_pool_receive(session->pool,session->out.data,session->out.size,true);
			if(!r)r=qcom_qtee_pool_callback(session->pool,session->out.data,session->out.size);
		}else r=qcom_qtee_refuse_callback(session->out.data,session->out.size);
		if(r){
			session->poisoned=true;
			return r;
		}
		session->callbacks++;
		if((int32_t)qcom_qtee_read32(session->out.data)){
			session->callback_replies++;
			if (session->pool || session->refuse_listeners)
				session->stopped = true;
		}
		desc=(qcom_scm_desc){
			.owner=50,.svc=6,.cmd=1,
			.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_RW,QCOM_SCM_VAL),
			.args={session->out.address,session->out.size},
		};
	}
}

static int invoke_checked(qcom_qtee_session*session,const char*phase,uint32_t object,uint32_t op,qcom_qtee_arg*args,uint32_t counts){
	int32_t result;
	session->phase=phase;
	int r=qcom_qtee_invoke(session,object,op,args,counts,&result);
	if(r)return r;
	if(result){
		log_error("phase=%s object_result=%d raw=%#x",phase,result,(uint32_t)result);
		return EREMOTEIO;
	}
	return 0;
}

int qcom_qtee_version_query(qcom_qtee_session*session,uint32_t*version){
	uint8_t uid[4],feature[4],reply[4];
	qcom_qtee_arg args[2]={{0},{0}};
	uint32_t env=0,service=0;
	int r,cleanup;
	if(!session||!version)return EINVAL;
	r=invoke_checked(session,"root-register",QCOM_QTEE_ROOT,5,args,0x1100);
	if(r)return r;
	env=args[1].object;
	if(!env)return EPROTO;
	qcom_qtee_write32(uid,2033);
	args[0]=(qcom_qtee_arg){.data=uid,.size=sizeof(uid)};
	args[1]=(qcom_qtee_arg){0};
	r=invoke_checked(session,"feature-open",env,0,args,0x1001);
	if(r)goto out;
	service=args[1].object;
	if(!service){r=EPROTO;goto out;}
	qcom_qtee_write32(feature,10);
	args[0]=(qcom_qtee_arg){.data=feature,.size=sizeof(feature)};
	args[1]=(qcom_qtee_arg){.data=reply,.size=sizeof(reply)};
	r=invoke_checked(session,"feature-version",service,0,args,0x11);
	if(!r&&args[1].size!=sizeof(reply))r=EPROTO;
	if(!r)*version=qcom_qtee_read32(reply);
out:
	if(service&&!session->poisoned){
		cleanup=invoke_checked(session,"feature-release",service,0xffff,NULL,0);
		if(!r)r=cleanup;
	}
	if(!session->poisoned){
		cleanup=invoke_checked(session,"env-release",env,0xffff,NULL,0);
		if(!r)r=cleanup;
	}
	return r;
}

static int qsee_result(qcom_qtee_session*session,const qcom_scm_res*response){
	if(response->result[0]==1||response->result[0]==2){
		log_error("refused QSEE listener id=%#llx; retaining shared buffers",(unsigned long long)response->result[2]);
		session->poisoned=true;
		return ENOTSUP;
	}
	if(response->result[0]&&response->result[0]!=UINT32_MAX){
		session->poisoned=true;
		return EPROTO;
	}
	return response->result[0]?EIO:0;
}

int qcom_qtee_keymint_lookup(qcom_qtee_session*session,uint32_t*app_id){
	qcom_scm_desc desc={
		.owner=50,.svc=1,.cmd=3,
		.arginfo=QCOM_SCM_ARGS(2,QCOM_SCM_RW,QCOM_SCM_VAL),
	};
	qcom_scm_res response={0};
	int r;
	if(!session||!session->ops||!session->in.data||!session->out.data||!app_id)return EINVAL;
	if(session->poisoned)return EIO;
	if(session->in.size<32||session->out.size<4)return EINVAL;
	session->phase="keymint-lookup";
	memset(session->in.data,0,session->in.size);
	memcpy(session->in.data,QCOM_QTEE_KEYMINT_NAME,sizeof(QCOM_QTEE_KEYMINT_NAME));
	desc.args[0]=session->in.address,desc.args[1]=sizeof(QCOM_QTEE_KEYMINT_NAME)-1U;
	r=session_call(session,&desc,&response);
	if(r){
		if(r!=ENOTSUP&&r!=EPROBE_DEFER)session->poisoned=true;
		return r;
	}
	if(response.result[0]==UINT32_MAX)return ENOENT;
	if((r=qsee_result(session,&response))!=0)return r;
	if(response.result[1]!=0xee01||!response.result[2]||response.result[2]>UINT32_MAX)return EPROTO;
	*app_id=(uint32_t)response.result[2];
	return 0;
}
