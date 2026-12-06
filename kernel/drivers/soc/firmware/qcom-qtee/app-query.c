/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-qtee"
#include"qcom-qtee-ram.h"
#include"qcom-qtee-rpmb.h"
#include"keymint.h"
#include<kernel/core/log.h>
#include<errno.h>
#include<string.h>

static int invoke(qcom_qtee_session*s,const char*phase,uint32_t object,uint32_t op,qcom_qtee_arg*args,uint32_t counts){
	int32_t result=QCOM_QTEE_UNAVAILABLE;
	int r;
	s->phase=phase;
	r=qcom_qtee_invoke(s,object,op,args,counts,&result);
	log_debug("phase=%s transport_r=%d object_valid=%u object_result=%d",phase,r,s->object_valid,result);
	return r?:result?EREMOTEIO:0;
}

static int open_service(qcom_qtee_session*s,uint32_t env,uint32_t uid,uint32_t*object,const char*phase){
	uint8_t value[4];
	qcom_qtee_arg args[2]={{.data=value,.size=sizeof(value)},{0}};
	int r;
	qcom_qtee_write32(value,uid);
	r=invoke(s,phase,env,0,args,0x1001);
	if(!r){*object=args[1].object;if(!*object)r=EPROTO;}
	return r;
}

static int rpmb_dispatch(void*data,void*buffer,size_t size){
	return qcom_qtee_rpmb_dispatch(data,buffer,size);
}

int qcom_qtee_readonly_app_query(qcom_qtee_session*s,qcom_qtee_rpmb*rpmb,const qcom_keymint_input*input){
	static const char name[]="keymaster64";
	qcom_qtee_arg args[3]={{0}};
	uint32_t env=0,registrar=0,client=0,app=0,memory=0,listener=0;
	uint8_t listener_id[4];
	int r,cleanup;
	if(!s||!s->pool||!input||!rpmb||rpmb->stopped||s->stopped)return EINVAL;
	r=invoke(s,"root-register",QCOM_QTEE_ROOT,5,args,0x1100);
	if(r)goto out;
	env=args[1].object;
	if(!env){r=EPROTO;goto out;}
	r=open_service(s,env,87,&registrar,"rpmb-registrar-open");
	if(r)goto out;
	r=qcom_qtee_ram_create_shared(s->pool,QCOM_QTEE_RPMB_SIZE,&memory);
	if(r)goto out;
	r=qcom_qtee_listener_create(s->pool,QCOM_QTEE_LISTENER_RPMB,&listener);
	if(r)goto out;
	r=qcom_qtee_listener_bind(s->pool,listener,memory,rpmb_dispatch,rpmb);
	if(r)goto out;
	qcom_qtee_write32(listener_id,8192);
	memset(args,0,sizeof(args));
	args[0]=(qcom_qtee_arg){.data=listener_id,.size=sizeof(listener_id)};
	args[1].object=listener,args[2].object=memory;
	r=invoke(s,"rpmb-register",registrar,0,args,0x201);
	if(r||rpmb->stopped||s->stopped)goto out;
	r=open_service(s,env,151,&client,"app-client-open");
	if(r||rpmb->stopped||s->stopped)goto out;
	memset(args,0,sizeof(args));
	args[0]=(qcom_qtee_arg){.data=(void*)name,.size=sizeof(name)-1U};
	log_debug("getAppObject name=%s RPMB writes=refused",name);
	r=invoke(s,"get-app-object",client,0,args,0x1001);
	if(!r){
		app=args[1].object;
		if(!app)r=EPROTO;
		else log_debug("getAppObject succeeded; RPMB requests=%u reads=%u stopped=%u",rpmb->requests,rpmb->reads,rpmb->stopped);
	}
	if(!r&&input&&!s->stopped&&!rpmb->stopped)r=qcom_keymint_gate(s,app,input);
out:
	if(rpmb->stopped||s->stopped)r=EROFS;
	uint32_t objects[]={app,client,registrar,env};
	static const char*const phases[]={"app-release","app-client-release","rpmb-registrar-release","env-release"};
	for(unsigned i=0;i<4&&!s->poisoned&&!s->stopped;i++){
		if(!objects[i])continue;
		cleanup=invoke(s,phases[i],objects[i],0xffff,NULL,0);
		if(!r)r=cleanup;
	}
	if(listener){cleanup=qcom_qtee_object_release(s->pool,listener);if(!r)r=cleanup;}
	if(memory){cleanup=qcom_qtee_object_release(s->pool,memory);if(!r)r=cleanup;}
	log_debug("read-only app query r=%d RPMB requests=%u reads=%u stopped=%u",r,rpmb->requests,rpmb->reads,rpmb->stopped);
	return r;
}
