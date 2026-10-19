/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-control"
#include"execution-private.h"
#include<kernel/fs/devtmpfs.h>
#include<linux/efi-exec.h>
#include<kernel/task/handoff.h>

static void domain_context_release(void*context){
	efi_domain_unref(context);
}

static efi_domain*request_domain(uint64_t id,uint64_t generation){
	efi_domain*domain=id<=1?efi_domain_default_get():efi_domain_find_get(id);
	efi_domain_info info;
	if(!domain)EPRET(ENOENT);
	if(efi_domain_query(domain,&info)||info.state!=EFI_DOMAIN_LIVE||(generation&&generation!=info.generation)){
		efi_domain_unref(domain);
		EPRET(ESTALE);
	}
	return domain;
}

static aux_efi_domain_state control_state(efi_domain_state state){
	switch(state){
		case EFI_DOMAIN_LIVE:return AUX_EFI_DOMAIN_LIVE;
		case EFI_DOMAIN_DYING:return AUX_EFI_DOMAIN_DYING;
		case EFI_DOMAIN_DEAD:return AUX_EFI_DOMAIN_DEAD;
		default:return AUX_EFI_DOMAIN_UNKNOWN;
	}
}

static aux_efi_execution_level control_execution(efi_execution_level execution){
	switch(execution){
		case EFI_EXECUTION_AUTO:return AUX_EFI_EXECUTION_AUTO;
		case EFI_EXECUTION_EL0:return AUX_EFI_EXECUTION_EL0;
		case EFI_EXECUTION_EL1:return AUX_EFI_EXECUTION_EL1;
		case EFI_EXECUTION_NATIVE:return AUX_EFI_EXECUTION_NATIVE;
		default:return AUX_EFI_EXECUTION_UNKNOWN;
	}
}

static int request_execution(uint32_t value,efi_execution_level*execution){
	switch((aux_efi_execution_level)value){
		case AUX_EFI_EXECUTION_AUTO:*execution=EFI_EXECUTION_AUTO;break;
		case AUX_EFI_EXECUTION_EL0:*execution=EFI_EXECUTION_EL0;break;
		case AUX_EFI_EXECUTION_EL1:*execution=EFI_EXECUTION_EL1;break;
		case AUX_EFI_EXECUTION_NATIVE:*execution=EFI_EXECUTION_NATIVE;break;
		default:return EINVAL;
	}
	return 0;
}

static void domain_info(efi_domain*domain,aux_efi_domain_info*output){
	efi_domain_info info={0};
	efi_domain_query(domain,&info);
	*output=(aux_efi_domain_info){
		.id=info.id,
		.generation=info.generation,
		.physical_start=info.physical_start,
		.pages=info.pages,
		.free_pages=info.free_pages,
		.memory_generation=info.memory_generation,
		.state=control_state(info.state),
		.execution=control_execution(info.execution),
	};
}

static int domain_request(mm_struct*mm,uint64_t command,uintn_t address){
	aux_efi_domain_request request;
	efi_domain*domain;
	int r=0;
	if(mm_copy_from_user(mm,&request,address,sizeof(request)))return EFAULT;
	if(request.version!=AUX_EFI_CONTROL_VERSION)return EINVAL;
	if(command!=AUX_EFI_CREATE&&request.reserve_mib)return EINVAL;
	if(command==AUX_EFI_CREATE){
		efi_execution_level execution;
		if((r=request_execution(request.execution,&execution)))return r;
		domain=efi_domain_create(request.reserve_order,execution);
		if(!domain)return errno?:ENOMEM;
		size_t reserve=request.reserve_mib==AUX_EFI_RESERVE_ALL?
			EFI_DOMAIN_RESERVE_ALL:(size_t)request.reserve_mib*(0x100000/PAGE_SIZE);
		if(request.reserve_mib&&(r=efi_domain_reserve(domain,reserve))){
			(void)efi_domain_destroy(domain);
			efi_domain_unref(domain);
			return r;
		}
	}else{
		domain=request_domain(request.id,request.generation);
		if(!domain)return errno?:ENOENT;
	}
	domain_info(domain,&request.info);
	request.id=request.info.id;
	request.generation=request.info.generation;
	if(command==AUX_EFI_DESTROY)r=efi_domain_destroy(domain);
	if(command==AUX_EFI_TERMINATE)r=efi_domain_terminate(domain);
	if(!r)domain_info(domain,&request.info);
	if(!r&&mm_copy_to_user(mm,address,&request,sizeof(request))){
		if(command==AUX_EFI_CREATE)(void)efi_domain_destroy(domain);
		r=EFAULT;
	}
	efi_domain_unref(domain);
	return r;
}

static int list_request(mm_struct*mm,uintn_t address){
	aux_efi_list_request*request=zalloc(sizeof(*request));
	efi_domain*domains[AUX_EFI_LIST_MAX];
	size_t count;
	int r=0;
	if(!request)return ENOMEM;
	if(mm_copy_from_user(mm,request,address,sizeof(*request))){
		r=EFAULT;
		goto done;
	}
	if(request->version!=AUX_EFI_CONTROL_VERSION||request->reserved||request->capacity>AUX_EFI_LIST_MAX){
		r=EINVAL;
		goto done;
	}
	if(!request->capacity){
		r=EINVAL;
		goto done;
	}
	efi_domain*default_domain=efi_domain_default_get();
	if(!default_domain){
		r=ENOMEM;
		goto done;
	}
	efi_domain_unref(default_domain);
	count=efi_domain_list_get(domains,request->capacity,request->cursor,&request->next);
	memset(request->domains,0,sizeof(request->domains));
	for(size_t i=0;i<count;i++){
		if(i<request->capacity)domain_info(domains[i],&request->domains[i]);
		efi_domain_unref(domains[i]);
	}
	request->count=count;
	if(mm_copy_to_user(mm,address,request,sizeof(*request)))r=EFAULT;
	else if(count>request->capacity)r=ENOSPC;
done:
	free(request);
	return r;
}

static int run_request(mm_struct*mm,uintn_t address){
	aux_efi_run_request*request=zalloc(sizeof(*request));
	char*argv[65]={0};
	char*envp[]={"PATH=/bin:/sbin","TERM=linux",NULL};
	efi_domain*domain=NULL;
	task*child=NULL,*pin=NULL;
	size_t argc=1,at=0;
	int r=0;
	if(!request)return ENOMEM;
	if(mm_copy_from_user(mm,request,address,sizeof(*request))){
		r=EFAULT;
		goto done;
	}
	if(request->version!=AUX_EFI_CONTROL_VERSION||request->arguments_size>AUX_EFI_ARGUMENT_BYTES||
		!request->path[0]||!memchr(request->path,0,sizeof(request->path))){
		r=EINVAL;
		goto done;
	}
	argv[0]=request->path;
	while(at<request->arguments_size){
		char*end=memchr(request->arguments+at,0,request->arguments_size-at);
		if(!end||argc>=ARRAY_SIZE(argv)-1){
			r=EINVAL;
			goto done;
		}
		argv[argc++]=request->arguments+at;
		at=end-request->arguments+1;
	}
	if(!(domain=request_domain(request->id,request->generation))){
		r=errno?:ENOENT;
		goto done;
	}
	efi_domain_info info={0};
	efi_domain_query(domain,&info);
	request->id=info.id,request->generation=info.generation;
	child=user_task_create_format_args("efi",request->path,argv,envp,"efi-arm64",domain,domain_context_release);
	domain=NULL; /* The copied start request owns the reference, including failure. */
	if(!child){
		r=errno?:ENOMEM;
		goto done;
	}
	pin=task_get(child);
	if((r=task_start(child))){
		user_task_discard(child);
		goto done;
	}
	if((r=task_join_handoff(child,NULL)))goto done;
	request->status=pin->image_status;
	request->status_valid=pin->image_status_valid;
	request->exit_code=pin->exit_code;
	if(pin->exec_error)r=pin->exec_error;
	else if(mm_copy_to_user(mm,address,request,sizeof(*request)))r=EFAULT;
done:
	if(r)log_warn("efi run %s: %s",request->path,strerror(r));
	if(pin)task_put(pin);
	efi_domain_unref(domain);
	free(request);
	return r;
}

static int control_ioctl(file*fo,uint64_t command,uint64_t value,mm_struct*mm,intn_t*result){
	(void)fo;
	if(!mm||!result||value>UINTN_MAX)return EFAULT;
	*result=0;
	switch(command){
		case AUX_EFI_CREATE:case AUX_EFI_QUERY:case AUX_EFI_DESTROY:case AUX_EFI_TERMINATE:return domain_request(mm,command,value);
		case AUX_EFI_LIST:return list_request(mm,value);
		case AUX_EFI_RUN:return run_request(mm,value);
		default:return ENOTTY;
	}
}

static const file_operations control_operations={.ioctl=control_ioctl};

static void control_init(void){
	if(sizeof(uintn_t)!=8)return;
	int r=devfs_register("efi",FILE_CHAR,((dev_t)10<<8)|252,0600,&control_operations,NULL);
	if(r)log_warn("cannot register /dev/efi: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(control_init);
