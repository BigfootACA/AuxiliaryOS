/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"form-browser-private.h"
#include"config-private.h"
#include"string-private.h"
#include"../input/input-private.h"
#include"../console/console-private.h"
#include"../call-private.h"
#include"../../execution/execution-private.h"
#include<kernel/core/log.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/task/task.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/crypt/crypto.h>

static bool set_matches(const efi_hii_ifr_set*set,const efi_guid*guid){
	if(!memcmp(&set->guid,guid,sizeof(*guid)))return true;
	for(unsigned i=0;i<set->class_count;i++)if(!memcmp(&set->classes[i],guid,sizeof(*guid)))return true;
	return false;
}

static efi_hii_ifr_set*set_find(efi_hii_ifr*ifr,const efi_guid*guid){
	if(guid){
		for(list*l=list_first(ifr->sets);l;l=list_next(l)){
			efi_hii_ifr_set*set=container_of(l,efi_hii_ifr_set,node);
			if(set_matches(set,guid))return set;
		}
		return NULL;
	}
	static const efi_guid setup=EFI_HII_PLATFORM_SETUP_FORMSET_GUID;
	for(list*l=list_first(ifr->sets);l;l=list_next(l)){
		efi_hii_ifr_set*set=container_of(l,efi_hii_ifr_set,node);
		if(set_matches(set,&setup))return set;
	}
	return NULL;
}

static efi_hii_ifr_form*form_find(const efi_hii_ifr_set*set,efi_form_id id){
	for(list*l=list_first(set->forms);l;l=list_next(l)){
		efi_hii_ifr_form*form=container_of(l,efi_hii_ifr_form,node);
		if(form->id==id)return form;
	}
	return NULL;
}

static efi_hii_ifr_question*question_at(const efi_hii_ifr_form*form,size_t index){
	size_t current=0;
	if(!form)return NULL;
	for(list*l=list_first(form->questions);l;l=list_next(l)){
		if(current++==index)return container_of(l,efi_hii_ifr_question,node);
	}
	return NULL;
}

static size_t question_count(const efi_hii_ifr_form*form){
	size_t count=0;
	if(!form)return 0;
	for(list*l=list_first(form->questions);l;l=list_next(l))count++;
	return count;
}

static size_t question_size(const efi_hii_ifr_question*question);
static void callback_regions_release(efi_hii_browser_session*session);
static efi_status browser_request(
	efi_provider_call*call,efi_hii_browser_session*session,
	efi_browser_action_request request,efi_hii_ifr_question*question
);
static efi_status browser_discard(efi_hii_browser_session*session,efi_hii_ifr_form*only_form);
static efi_status browser_submit_done(efi_provider_call*call,efi_hii_browser_session*session);

static efi_hii_ifr_eval eval_init(efi_hii_browser_session*session,const efi_hii_ifr_question*question){
	efi_hii_ifr_eval eval={
		.set=session->set,
		.form=session->form,
		.current=question,
		.budget=EFI_HII_IFR_EXPR_LIMIT,
	};
	return eval;
}

static efi_hii_ifr_display_state question_state(
	efi_hii_browser_session*session,const efi_hii_ifr_question*question
){
	efi_hii_ifr_eval eval=eval_init(session,question);
	return efi_hii_ifr_question_state(&eval,question);
}

static bool question_visible(efi_hii_browser_session*session,const efi_hii_ifr_question*question){
	efi_hii_ifr_display_state state=question_state(session,question);
	return state==EFI_HII_IFR_DISPLAY_NORMAL||state==EFI_HII_IFR_DISPLAY_GRAY_OUT;
}

static bool question_store_supported(
	efi_hii_browser_session*session,const efi_hii_ifr_question*question
){
	if(!question->store)return true;
	efi_hii_ifr_store*store=efi_hii_ifr_store_find(session->set,question->store);
	return store&&(store->kind==EFI_HII_VARSTORE_EFI||
		(session->storage_enabled&&store->loaded));
}

static bool question_editable(efi_hii_browser_session*session,const efi_hii_ifr_question*question){
	return question_state(session,question)==EFI_HII_IFR_DISPLAY_NORMAL&&
		question_store_supported(session,question);
}

static efi_hii_ifr_question*question_visible_at(efi_hii_browser_session*session,size_t index){
	efi_hii_ifr_question*question=question_at(session->form,index);
	return question&&question_visible(session,question)?question:NULL;
}

static void cursor_normalize(efi_hii_browser_session*session){
	if(question_visible_at(session,session->cursor))return;
	size_t count=question_count(session->form);
	for(size_t i=session->cursor+1;i<count;i++){
		if(question_visible_at(session,i)){
			session->cursor=i;
			return;
		}
	}
	for(size_t i=session->cursor;i;i--){
		if(question_visible_at(session,i-1)){
			session->cursor=i-1;
			return;
		}
	}
	session->cursor=0;
}

static bool cursor_move(efi_hii_browser_session*session,bool forward){
	size_t count=question_count(session->form);
	if(forward){
		for(size_t i=session->cursor+1;i<count;i++)if(question_visible_at(session,i)){
			session->cursor=i;
			return true;
		}
	}else for(size_t i=session->cursor;i;i--)if(question_visible_at(session,i-1)){
		session->cursor=i-1;
		return true;
	}
	return false;
}

static bool callback_question(const efi_hii_ifr_question*question){
	return question&&(question->flags&EFI_IFR_FLAG_CALLBACK);
}

static uint8_t callback_type(const efi_hii_ifr_question*question){
	if(question->opcode==EFI_IFR_CHECKBOX_OP)return EFI_IFR_TYPE_BOOLEAN;
	if(question->opcode==EFI_IFR_STRING_OP||question->opcode==EFI_IFR_PASSWORD_OP)
		return EFI_IFR_TYPE_STRING;
	if(question->opcode==EFI_IFR_ORDERED_LIST_OP)return EFI_IFR_TYPE_BUFFER;
	if(question->opcode==EFI_IFR_ACTION_OP)return EFI_IFR_TYPE_ACTION;
	if(question->opcode==EFI_IFR_REF_OP)return EFI_IFR_TYPE_REF;
	if(question->opcode==EFI_IFR_NUMERIC_OP||question->opcode==EFI_IFR_ONE_OF_OP){
		switch(question->width){
			case 1:return EFI_IFR_TYPE_NUM_SIZE_8;
			case 2:return EFI_IFR_TYPE_NUM_SIZE_16;
			case 4:return EFI_IFR_TYPE_NUM_SIZE_32;
			case 8:return EFI_IFR_TYPE_NUM_SIZE_64;
			default:return EFI_IFR_TYPE_UNDEFINED;
		}
	}
	return EFI_IFR_TYPE_UNDEFINED;
}

static size_t callback_value_size(const efi_hii_ifr_question*question,uint8_t type){
	return type==EFI_IFR_TYPE_BUFFER?question_size(question):sizeof(efi_ifr_type_value);
}

static void*question_value(const efi_hii_ifr_question*question){
	return question->text?(void*)question->text:question->buffer?
		(void*)question->buffer:(void*)&question->value;
}

static void question_sync(efi_hii_browser_session*session,efi_hii_ifr_question*source){
	efi_hii_ifr_store*store=efi_hii_ifr_store_find(session->set,source->store);
	size_t size=question_size(source);
	if(!store||store->kind==EFI_HII_VARSTORE_EFI||!store->loaded||!size||
		source->offset>store->size||size>store->size-source->offset)return;
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			size_t other=question_size(question);
			if(question==source||question->store!=source->store||!other||
				question->offset>store->size||other>store->size-question->offset)continue;
			size_t start=MAX(source->offset,question->offset);
			size_t end=MIN(source->offset+size,question->offset+other);
			if(start>=end)continue;
			uint8_t*destination=question_value(question);
			const uint8_t*input=question_value(source);
			if(!memcmp(destination+start-question->offset,input+start-source->offset,end-start))continue;
			memcpy(destination+start-question->offset,input+start-source->offset,end-start);
			question->changed=memcmp(destination,store->data+question->offset,other)!=0;
			question->revision++;
		}
	}
}

static bool question_first_name(efi_hii_browser_session*session,const efi_hii_ifr_question*target){
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(question==target)return true;
			if(question->store==target->store&&question_size(question)&&question->offset==target->offset)
				return false;
		}
	}
	return false;
}

static efi_status callback_value_copy(
	efi_hii_browser_session*session,efi_hii_ifr_question*question,uint8_t type,bool from_guest
){
	if(!session->callback_value)return EFI_INVALID_PARAMETER;
	size_t size=callback_value_size(question,type);
	void*value=mm_pinned_data(session->callback_value->memory);
	efi_status status=EFI_SUCCESS;
	mutex_lock_uninterruptible(&session->lock);
	if(from_guest&&question->revision!=session->callback_revision)goto done;
	if(!from_guest)session->callback_revision=question->revision;
	if(type==EFI_IFR_TYPE_STRING){
		efi_provider_instance*instance=efi_provider_call_get(
			session->hii->domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
		);
		if(!instance){status=EFI_NOT_READY;goto done;}
		if(from_guest){
			efi_string_id id=((efi_ifr_type_value*)value)->string;
			status=efi_hii_browser_string_read(session->hii,session->set->hii_handle,
				id,question->text,question->width/sizeof(char16));
		}else{
			status=efi_hii_browser_string_write(session->hii,session->set->hii_handle,
				&question->browser_token,question->text,question->width/sizeof(char16));
			if(status==EFI_SUCCESS)((efi_ifr_type_value*)value)->string=question->browser_token;
		}
		efi_provider_call_put(session->hii->domain,instance);
		goto done;
	}
	if(from_guest){
		if(type==EFI_IFR_TYPE_BUFFER)memcpy(question_value(question),value,size);
		else memcpy(&question->value,value,MIN(size,sizeof(question->value)));
	}else if(type==EFI_IFR_TYPE_BUFFER)memcpy(value,question_value(question),size);
	else memcpy(value,&question->value,sizeof(question->value));
done:
	if(from_guest&&status==EFI_SUCCESS&&question->changed&&question->revision==session->callback_revision)
		question_sync(session,question);
	mutex_unlock(&session->lock);
	return status;
}

static efi_hii_ifr_question*callback_question_at(
	efi_hii_browser_session*session,size_t index
){
	efi_hii_ifr_question*question=question_at(session->form,index);
	if(!callback_question(question))return NULL;
	if(efi_hii_ifr_question_state(&(efi_hii_ifr_eval){
		.set=session->set,.form=session->form,.current=question,.budget=EFI_HII_IFR_EXPR_LIMIT,
	},question)==EFI_HII_IFR_DISPLAY_DISABLE)return NULL;
	return question;
}

static const efi_guid config_access_guid=EFI_HII_CONFIG_ACCESS_PROTOCOL_GUID;

static efi_status callback_begin(
	efi_provider_call*call,efi_hii_browser_session*session,efi_browser_action action,
	efi_hii_ifr_question*question
){
	if(!call||!session->set->driver)return EFI_UNSUPPORTED;
	efi_protocol_view access;
	if(efi_protocol_view_get(session->hii->domain,session->set->driver,&config_access_guid,&access)!=EFI_SUCCESS)
		return EFI_UNSUPPORTED;
	efi_hii_config_access_protocol protocol;
	if(mm_copy_from_user(session->hii->domain->mm,&protocol,access.interface,sizeof(protocol)))
		return EFI_INVALID_PARAMETER;
	if(!protocol.callback||!efi_guest_address_valid(session->hii->domain->mm,(uintn_t)protocol.callback))
		return EFI_UNSUPPORTED;
	uint8_t type=callback_type(question);
	if(type==EFI_IFR_TYPE_UNDEFINED)return EFI_UNSUPPORTED;
	size_t size=callback_value_size(question,type);
	callback_regions_release(session);
	efi_status status=efi_domain_allocate_region(
		session->hii->domain,efi_bs_data,size,VM_READ|VM_WRITE,&session->callback_value
	);
	if(status!=EFI_SUCCESS)return status;
	status=efi_domain_allocate_region(
		session->hii->domain,efi_bs_data,sizeof(efi_browser_action_request),VM_READ|VM_WRITE,
		&session->callback_request
	);
	if(status!=EFI_SUCCESS){
		callback_regions_release(session);
		return status;
	}
	status=callback_value_copy(session,question,type,false);
	if(status!=EFI_SUCCESS){
		callback_regions_release(session);
		return status;
	}
	efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
	memcpy(mm_pinned_data(session->callback_request->memory),&request,sizeof(request));
	uintn_t function=(uintn_t)protocol.callback;
	efi_image_record*record=efi_provider_call_image_get(call,function);
	if(!record){
		callback_regions_release(session);
		return EFI_ACCESS_DENIED;
	}
	session->callback_action=action;
	session->callback_question=question;
	session->callback_access=access;
	uintn_t args[]={
		access.interface,action,question->id,type,
		mm_pinned_phys(session->callback_value->memory),
		mm_pinned_phys(session->callback_request->memory),
	};
	status=efi_provider_call_upcall(call,record,function,args,ARRAY_SIZE(args));
	efi_image_unref(record);
	if(status!=EFI_SUCCESS){
		callback_regions_release(session);
		return status;
	}
	return EFI_NOT_READY;
}

static efi_status callback_next(efi_provider_call*call,efi_hii_browser_session*session);
static efi_status callback_start(
	efi_provider_call*call,efi_hii_browser_session*session,efi_browser_action action
);

static efi_status callback_action_done(efi_provider_call*call,efi_hii_browser_session*session){
	unsigned action=session->callback_action;
	efi_status failure=session->callback_failure;
	session->callback_failure=EFI_SUCCESS;
	session->callback_action=0;
	session->callback_question=NULL;
	session->callback_cursor=0;
	if(action==EFI_BROWSER_ACTION_FORM_OPEN){
		session->callback_action=EFI_BROWSER_ACTION_RETRIEVE;
		return callback_next(call,session);
	}
	if(action==EFI_BROWSER_ACTION_SUBMITTED&&session->submit_close){
		session->submit_close=false;
		return callback_start(call,session,EFI_BROWSER_ACTION_FORM_CLOSE);
	}
	if(action==EFI_BROWSER_ACTION_FORM_CLOSE){
		if(session->navigation_form&&failure==EFI_SUCCESS){
			mutex_lock_uninterruptible(&session->lock);
			session->form=session->navigation_form;
			session->cursor=session->navigation_cursor;
			session->navigation_form=NULL;
			cursor_normalize(session);
			bool visible=question_visible_at(session,session->cursor)!=NULL;
			mutex_unlock(&session->lock);
			if(!visible){
				__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
				return EFI_NOT_FOUND;
			}
			return callback_start(call,session,EFI_BROWSER_ACTION_FORM_OPEN);
		}
		session->navigation_form=NULL;
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		return failure;
	}
	return EFI_SUCCESS;
}

static efi_status callback_fail(
	efi_provider_call*call,efi_hii_browser_session*session,efi_status failure
){
	if(session->callback_action==EFI_BROWSER_ACTION_FORM_CLOSE){
		callback_regions_release(session);
		session->callback_action=0;
		session->callback_question=NULL;
		session->callback_cursor=0;
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		return failure;
	}
	callback_regions_release(session);
	session->callback_action=0;
	session->callback_question=NULL;
	session->callback_cursor=0;
	session->callback_failure=failure;
	efi_status status=callback_start(call,session,EFI_BROWSER_ACTION_FORM_CLOSE);
	if(status==EFI_NOT_READY)return status;
	if(status==EFI_SUCCESS)return failure;
	session->callback_failure=EFI_SUCCESS;
	__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
	return status;
}

static efi_status callback_next(efi_provider_call*call,efi_hii_browser_session*session){
	while(session->callback_cursor<question_count(session->form)){
		efi_hii_ifr_question*question=callback_question_at(session,session->callback_cursor++);
		if(!question)continue;
		efi_status status=callback_begin(call,session,session->callback_action,question);
		if(status==EFI_UNSUPPORTED)continue;
		if(status!=EFI_NOT_READY)return callback_fail(call,session,status);
		return status;
	}
	return callback_action_done(call,session);
}

static efi_status callback_start(
	efi_provider_call*call,efi_hii_browser_session*session,efi_browser_action action
){
	session->callback_action=action;
	session->callback_cursor=0;
	return callback_next(call,session);
}

static efi_status callback_restore(efi_hii_browser_session*session){
	efi_hii_ifr_question*question=session->callback_question;
	if(!question||!session->callback_before_valid)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&session->lock);
	if(question->revision==session->callback_revision){
		if(question->buffer||question->text)
			memcpy(question_value(question),session->callback_before_buffer,session->callback_before_size);
		else memcpy(question_value(question),&session->callback_before,sizeof(session->callback_before));
		question->changed=session->callback_before_changed;
		question_sync(session,question);
	}
	mutex_unlock(&session->lock);
	return EFI_SUCCESS;
}

static efi_status callback_resume(
	efi_provider_call*call,efi_hii_browser_session*session,efi_status status
){
	if(__atomic_load_n(&session->closing,__ATOMIC_ACQUIRE)){
		callback_regions_release(session);
		session->callback_question=NULL;
		return EFI_ABORTED;
	}
	unsigned action=session->callback_action;
	efi_hii_ifr_question*question=session->callback_question;
	efi_protocol_view access;
	if(efi_protocol_view_get(session->hii->domain,session->callback_access.handle,
		&config_access_guid,&access)!=EFI_SUCCESS||access.interface!=session->callback_access.interface||
		access.sequence!=session->callback_access.sequence){
		callback_regions_release(session);
		session->callback_action=0;
		session->callback_question=NULL;
		session->callback_cursor=0;
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		return EFI_MEDIA_CHANGED;
	}
	bool unsupported=status==EFI_UNSUPPORTED;
	if(unsupported)status=EFI_SUCCESS;
	if(status!=EFI_SUCCESS){
		if(action==EFI_BROWSER_ACTION_CHANGING){
			(void)callback_restore(session);
			callback_regions_release(session);
			session->callback_action=0;
			session->callback_question=NULL;
			return EFI_SUCCESS;
		}
		return callback_fail(call,session,status);
	}
	if(action==EFI_BROWSER_ACTION_CHANGING){
		if(!unsupported){
			status=callback_value_copy(session,question,callback_type(question),true);
			if(status!=EFI_SUCCESS)return callback_fail(call,session,status);
		}
		callback_regions_release(session);
		session->callback_action=0;
		session->callback_question=NULL;
		return callback_begin(call,session,EFI_BROWSER_ACTION_CHANGED,question);
	}
	if(action==EFI_BROWSER_ACTION_CHANGED){
		if(!unsupported){
			status=callback_value_copy(session,question,callback_type(question),true);
			if(status!=EFI_SUCCESS)return callback_fail(call,session,status);
		}
		efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
		memcpy(&request,mm_pinned_data(session->callback_request->memory),sizeof(request));
		callback_regions_release(session);
		session->callback_action=0;
		session->callback_question=NULL;
		return browser_request(call,session,request,question);
	}
	if(action==EFI_BROWSER_ACTION_RETRIEVE&&!unsupported){
		status=callback_value_copy(session,question,callback_type(question),true);
		if(status!=EFI_SUCCESS)return callback_fail(call,session,status);
	}
	callback_regions_release(session);
	return callback_next(call,session);
}

static efi_hii_ifr_default*question_default(const efi_hii_ifr_question*question,uint16_t id){
	for(list*l=list_first(question->defaults);l;l=list_next(l)){
		container_val(value,l,efi_hii_ifr_default,node);
		if(value->id==id)return value;
	}
	return NULL;
}

static size_t question_size(const efi_hii_ifr_question*question){
	return question->buffer?question->buffer_size:question->width;
}

static efi_status question_default_expression(
	efi_hii_browser_session*session,efi_hii_ifr_question*question,const efi_hii_ifr_default*value
){
	efi_hii_ifr_eval eval=eval_init(session,question);
	eval.depth=0;
	eval.budget=EFI_HII_IFR_EXPR_LIMIT;
	efi_hii_ifr_value result={0};
	efi_status status=EFI_INVALID_PARAMETER;
	if(!efi_hii_ifr_expr_eval(&eval,value->expr,&result))goto done;
	if(question->text){
		if(result.type!=EFI_IFR_TYPE_STRING||
			result.units<question->min_units||result.units>question->max_units)goto done;
		memzero(question->text,question->width);
		memcpy(question->text,result.text,result.units*sizeof(char16));
		status=EFI_SUCCESS;
	}else if(question->buffer){
		goto done;
	}else{
		if(result.type==EFI_IFR_TYPE_STRING)goto done;
		uint64_t number=result.number;
		size_t width=question->width;
		if(width&&width<sizeof(uint64_t)&&
			number>(UINT64_C(1)<<(width*8))-1)goto done;
		if((question->opcode==EFI_IFR_NUMERIC_OP||question->opcode==EFI_IFR_ONE_OF_OP)&&
			(number<question->minimum||number>question->maximum))goto done;
		if(question->opcode==EFI_IFR_CHECKBOX_OP&&number>1)goto done;
		memzero(&question->value,sizeof(question->value));
		question->value.u64=number;
		status=EFI_SUCCESS;
	}
done:
	efi_hii_ifr_value_free(&result);
	return status;
}

static efi_status question_default_apply(
	efi_hii_browser_session*session,efi_hii_ifr_question*question,uint16_t id
){
	efi_hii_ifr_default*value=question_default(question,id);
	if(value&&value->expr)return question_default_expression(session,question,value);
	if(question->text){
		size_t units=question->width/sizeof(char16);
		memzero(question->text,question->width);
		if(value&&value->type==EFI_IFR_TYPE_STRING&&value->text&&units){
			size_t copy=MIN(value->units,units-1);
			memcpy(question->text,value->text,copy*sizeof(char16));
		}
	}else if(question->buffer){
		memzero(question->buffer,question->buffer_size);
		if(value&&value->type==EFI_IFR_TYPE_BUFFER&&value->buffer_size==question->buffer_size)
			memcpy(question->buffer,value->buffer,question->buffer_size);
	}else if(value){
		question->value=value->value;
	}else{
		memzero(&question->value,sizeof(question->value));
		if(question->opcode==EFI_IFR_NUMERIC_OP||question->opcode==EFI_IFR_ONE_OF_OP)
			question->value.u64=question->default_value;
		else if(question->opcode==EFI_IFR_CHECKBOX_OP)
			question->value.b=!!question->default_value;
	}
	return EFI_SUCCESS;
}

static bool session_active(const efi_hii_browser_session*session){
	return session&&__atomic_load_n(&session->active,__ATOMIC_ACQUIRE);
}

static efi_status browser_commit(
	efi_hii_browser_session*session,efi_hii_ifr_form*only_form,efi_hii_ifr_question*only_question
);

static void callback_regions_release(efi_hii_browser_session*session){
	if(session->callback_value){
		(void)efi_domain_release_region(session->domain,session->callback_value);
		session->callback_value=NULL;
	}
	if(session->callback_request){
		(void)efi_domain_release_region(session->domain,session->callback_request);
		session->callback_request=NULL;
	}
	free(session->callback_before_buffer);
	session->callback_before_buffer=NULL;
	session->callback_before_size=0;
	session->callback_before_valid=false;
}

static void session_get(efi_hii_browser_session*session){
	__atomic_add_fetch(&session->refs,1,__ATOMIC_ACQ_REL);
}

static void session_release(efi_hii_browser_session*session){
	if(__atomic_sub_fetch(&session->refs,1,__ATOMIC_ACQ_REL))return;
	efi_hii_browser_session*parent=session->parent;
	efi_hii_browser_session*retry=session->retry;
	efi_hii_browser_storage_release(session);
	callback_regions_release(session);
	efi_hii_ifr_free(&session->ifr);
	free(session);
	if(parent)session_release(parent);
	if(retry)session_release(retry);
}

static efi_hii_browser_session*session_peek(efi_form_browser_state*state){
	mutex_lock_uninterruptible(&state->lock);
	efi_hii_browser_session*session=state->session;
	if(session)session_get(session);
	mutex_unlock(&state->lock);
	return session;
}

static efi_hii_browser_session*session_get_active(efi_form_browser_state*state){
	mutex_lock_uninterruptible(&state->lock);
	efi_hii_browser_session*session=state->session;
	if(session&&session_active(session)&&!__atomic_load_n(&session->closing,__ATOMIC_ACQUIRE))
		session_get(session);
	else session=NULL;
	mutex_unlock(&state->lock);
	return session;
}

static efi_status session_install(
	efi_form_browser_state*state,efi_hii_browser_session*session,efi_provider_call*call
){
	mutex_lock_uninterruptible(&state->lock);
#ifdef CONFIG_SELFTEST
	if(state->test_abort){
		mutex_unlock(&state->lock);
		return EFI_ABORTED;
	}
#endif
	if(state->popup_active){
		mutex_unlock(&state->lock);
		return EFI_ACCESS_DENIED;
	}
	efi_hii_browser_session*previous=state->session;
	if(previous&&session_active(previous)){
		if(!call||previous->owner!=task_current()||(!previous->callback_question&&!previous->storage)){
			mutex_unlock(&state->lock);
			return EFI_ACCESS_DENIED;
		}
		session_get(previous);
		session->parent=previous;
	}else if(previous&&call&&previous->owner==task_current()&&
		!__atomic_load_n(&previous->closing,__ATOMIC_ACQUIRE)&&
		(previous->retryable||previous->retry)&&
		previous->set->hii_handle==session->set->hii_handle&&
		!memcmp(&previous->set->guid,&session->set->guid,sizeof(efi_guid))){
		session->retry=previous->retry?previous->retry:previous;
		session_get(session->retry);
	}
	session->owner=call?task_current():NULL;
	session_get(session);
	state->session=session;
	mutex_unlock(&state->lock);
	if(previous)session_release(previous);
	return EFI_SUCCESS;
}

static void session_ready(efi_hii_browser_session*session){
	__atomic_store_n(&session->ready,true,__ATOMIC_RELEASE);
#ifdef CONFIG_SELFTEST
	efi_form_browser_state*state=session->hii&&session->hii->domain?
		efi_provider_state(session->hii->domain,EFI_PROVIDER_FORM_BROWSER):NULL;
	if(state)complete(&state->browser_ready);
#endif
}

static void session_restore(efi_form_browser_state*state,efi_hii_browser_session*session){
	bool restored=false;
	mutex_lock_uninterruptible(&state->lock);
	if(state->session==session&&session->parent){
		session_get(session->parent);
		state->session=session->parent;
		restored=true;
	}
	mutex_unlock(&state->lock);
	if(restored)session_release(session);
}

static efi_status question_reset(efi_hii_browser_session*session,efi_hii_ifr_question*question){
	efi_status status=question_default_apply(
		session,question,EFI_HII_DEFAULT_CLASS_STANDARD
	);
	if(status!=EFI_SUCCESS)return status;
	efi_hii_ifr_store*store=efi_hii_ifr_store_find(session->set,question->store);
	size_t size=question_size(question);
	if(store&&store->kind!=EFI_HII_VARSTORE_EFI&&store->loaded&&size&&
		question->offset<=store->size&&size<=store->size-question->offset){
		question->changed=memcmp(question_value(question),store->data+question->offset,size)!=0;
		question->revision++;
		question_sync(session,question);
	}else question->changed=false;
	return status;
}

static efi_status questions_reset(efi_hii_browser_session*session,efi_hii_ifr_form*form){
	if(!form)return EFI_INVALID_PARAMETER;
	for(list*l=list_first(form->questions);l;l=list_next(l)){
		efi_status status=question_reset(
			session,container_of(l,efi_hii_ifr_question,node)
		);
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

static efi_status store_prepare(efi_hii_browser_session*session,efi_hii_ifr_store*store){
	if(store->kind==EFI_HII_VARSTORE_NAME_VALUE||store->data)return EFI_SUCCESS;
	if(!store->size)return EFI_INVALID_PARAMETER;
	store->data=zalloc(store->size);
	if(!store->data)return EFI_OUT_OF_RESOURCES;
	if(store->kind!=EFI_HII_VARSTORE_EFI)return EFI_SUCCESS;
	uintn_t size=store->size;
	uint32_t attributes=0;
	efi_status status=efi_variable_get(
		session->hii->domain,store->name,&store->guid,&attributes,&size,store->data
	);
	if(status==EFI_NOT_FOUND||status==EFI_BUFFER_TOO_SMALL||status==EFI_BAD_BUFFER_SIZE||
		(status==EFI_SUCCESS&&(size!=store->size||attributes!=store->attributes))){
		memzero(store->data,store->size);
		return EFI_SUCCESS;
	}
	store->loaded=status==EFI_SUCCESS;
	return status;
}

static efi_status question_load(efi_hii_browser_session*session,efi_hii_ifr_question*question){
	efi_hii_ifr_store*store=question->store?
		efi_hii_ifr_store_find(session->set,question->store):NULL;
	size_t width=question_size(question);
	size_t store_size=store?store->size:0;
	if(!store||!store->data||!store->loaded||
		!width||question->offset>store_size||width>store_size-question->offset){
		efi_status status=question_default_apply(
			session,question,EFI_HII_DEFAULT_CLASS_STANDARD
		);
		question->changed=false;
		return status;
	}
	const uint8_t*bytes=store->data+question->offset;
	if(question->text){
		memcpy(question->text,bytes,width);
		question->text[width/sizeof(char16)-1]=0;
	}else if(question->buffer){
		memcpy(question->buffer,bytes,width);
	}else{
		memzero(&question->value,sizeof(question->value));
		memcpy(&question->value,bytes,MIN(width,sizeof(question->value)));
	}
	question->changed=false;
	return EFI_SUCCESS;
}

static void questions_retry(efi_hii_browser_session*session){
	efi_hii_browser_session*retry=session->retry;
	if(!retry)return;
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		efi_hii_ifr_form*old_form=form_find(retry->set,form->id);
		if(!old_form)continue;
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			efi_hii_ifr_store*store=efi_hii_ifr_store_find(session->set,question->store);
			efi_hii_ifr_store*old_store=efi_hii_ifr_store_find(retry->set,question->store);
			if(!store||!old_store||store->kind==EFI_HII_VARSTORE_EFI||
				store->kind!=old_store->kind||store->size!=old_store->size||
				memcmp(&store->guid,&old_store->guid,sizeof(efi_guid))||
				!!store->name!=!!old_store->name||
				(store->name&&wcscmp(store->name,old_store->name)))continue;
			for(list*o=list_first(old_form->questions);o;o=list_next(o)){
				container_val(old,o,efi_hii_ifr_question,node);
				size_t size=question_size(question);
				if(!old->changed||!size||old->id!=question->id||old->store!=question->store||
					old->opcode!=question->opcode||old->offset!=question->offset||
					question_size(old)!=size||!!old->text!=!!question->text||
					!!old->var_name!=!!question->var_name||
					(old->var_name&&wcscmp(old->var_name,question->var_name)))continue;
				memcpy(question_value(question),question_value(old),size);
				question->changed=true;
				question->revision++;
				question_sync(session,question);
				break;
			}
		}
	}
	session->retry=NULL;
	session_release(retry);
}

static efi_status questions_load(efi_hii_browser_session*session,efi_hii_ifr_set*set){
	efi_status status=EFI_SUCCESS;
	mutex_lock_uninterruptible(&session->lock);
	for(list*l=list_first(set->stores);l;l=list_next(l)){
		container_val(store,l,efi_hii_ifr_store,node);
		status=store_prepare(session,store);
		if(status!=EFI_SUCCESS)goto done;
	}
	for(list*f=list_first(set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(session->storage_initialized&&question->changed)continue;
			status=question_load(session,question);
			if(status!=EFI_SUCCESS)goto done;
		}
	}
	if(session->storage_initialized)questions_retry(session);
done:
	mutex_unlock(&session->lock);
	return status;
}

void efi_hii_browser_clear(efi_form_browser_state*state){
#ifdef CONFIG_SELFTEST
	uintn_t handshake=0;
#endif
	mutex_lock_uninterruptible(&state->lock);
	efi_hii_browser_session*session=state->session;
	state->session=NULL;
	state->popup_sequence++;
	state->popup_epoch++;
	state->popup_active=false;
#ifdef CONFIG_SELFTEST
	handshake=state->test_handshake_event;
	state->test_handshake_event=0;
#endif
	for(efi_hii_browser_session*current=session;current;current=current->parent){
		mutex_lock_uninterruptible(&current->lock);
		__atomic_store_n(&current->closing,true,__ATOMIC_RELEASE);
		__atomic_store_n(&current->active,false,__ATOMIC_RELEASE);
		mutex_unlock(&current->lock);
		wait_queue_wake_all(&current->wake);
	}
	mutex_unlock(&state->lock);
#ifdef CONFIG_SELFTEST
	if(handshake)(void)efi_event_signal(state->domain,handshake);
#endif
	efi_input_state*input=efi_provider_state(state->domain,EFI_PROVIDER_INPUT);
	if(input)efi_input_wake_waiters(input);
	if(session)session_release(session);
}

#ifdef CONFIG_SELFTEST
void efi_hii_browser_test_handshake(efi_form_browser_state*state,uintn_t event){
	if(!state)return;
	mutex_lock_uninterruptible(&state->lock);
	state->test_handshake_event=event;
	mutex_unlock(&state->lock);
}

void efi_hii_browser_test_abort(efi_form_browser_state*state){
	if(!state)return;
	mutex_lock_uninterruptible(&state->lock);
	state->test_abort=true;
	mutex_unlock(&state->lock);
	efi_hii_browser_clear(state);
}
#endif

static efi_status select_form(
	efi_hii_browser_session*session,const efi_guid*guid,efi_form_id id
){
	session->set=set_find(&session->ifr,guid);
	if(!session->set)return EFI_NOT_FOUND;
	if(!session->set->forms)return EFI_NOT_FOUND;
	session->form=id?form_find(session->set,id):
		container_of(list_first(session->set->forms),efi_hii_ifr_form,node);
	if(!session->form||!question_count(session->form))return EFI_NOT_FOUND;
	session->cursor=0;
	session->request=EFI_BROWSER_ACTION_REQUEST_NONE;
	efi_status status=questions_load(session,session->set);
	if(status!=EFI_SUCCESS)return status;
	cursor_normalize(session);
	__atomic_store_n(&session->active,true,__ATOMIC_RELEASE);
	session_ready(session);
	return EFI_SUCCESS;
}

static efi_status queue_key(efi_hii_browser_session*session,const efi_key_data*key){
	mutex_lock_uninterruptible(&session->lock);
	if(session->key_count==EFI_HII_BROWSER_KEY_CAPACITY){
		mutex_unlock(&session->lock);
		return EFI_OUT_OF_RESOURCES;
	}
	session->keys[(session->key_head+session->key_count)%EFI_HII_BROWSER_KEY_CAPACITY]=*key;
	session->key_count++;
	mutex_unlock(&session->lock);
	wait_queue_wake_all(&session->wake);
	return EFI_SUCCESS;
}

static bool pop_queued_key(efi_hii_browser_session*session,efi_key_data*key){
	bool found=false;
	mutex_lock_uninterruptible(&session->lock);
	if(session->key_count){
		*key=session->keys[session->key_head];
		session->key_head=(session->key_head+1)%EFI_HII_BROWSER_KEY_CAPACITY;
		session->key_count--;
		found=true;
	}
	mutex_unlock(&session->lock);
	return found;
}

static bool option_value(const efi_hii_ifr_option*option,uint64_t value,size_t width){
	uint64_t candidate=0;
	memcpy(&candidate,&option->value,width);
	return candidate==value;
}

static efi_status cycle_one_of(efi_hii_ifr_question*question,bool forward){
	efi_hii_ifr_option*selected=NULL,*before=NULL,*after=NULL,*first=NULL,*last=NULL;
	for(list*l=list_first(question->options);l;l=list_next(l)){
		efi_hii_ifr_option*option=container_of(l,efi_hii_ifr_option,node);
		if(!first)first=option;
		if(selected&&!after)after=option;
		if(option_value(option,question->value.u64,question->width))selected=option;
		if(!selected)before=option;
		last=option;
	}
	efi_hii_ifr_option*next=forward?after?after:first:selected?before?before:last:last;
	if(!next)return EFI_UNSUPPORTED;
	question->value.u64=0;
	memcpy(&question->value,&next->value,question->width);
	question->changed=true;
	return EFI_SUCCESS;
}

static efi_status insert_text(efi_hii_ifr_question*question,char16 character){
	if(!question->text||character<0x20||character==0x7f)return EFI_UNSUPPORTED;
	size_t units=question->width/sizeof(char16);
	size_t length=0;
	while(length<units&&question->text[length])length++;
	if(length+1>=units)return EFI_BUFFER_TOO_SMALL;
	question->text[length]=character;
	question->text[length+1]=0;
	question->changed=true;
	return EFI_SUCCESS;
}

static efi_status text_backspace(efi_hii_ifr_question*question){
	if(!question->text)return EFI_UNSUPPORTED;
	size_t units=question->width/sizeof(char16),length=0;
	while(length<units&&question->text[length])length++;
	if(!length)return EFI_SUCCESS;
	question->text[--length]=0;
	question->changed=true;
	return EFI_SUCCESS;
}

static efi_status numeric_step(efi_hii_ifr_question*question,bool increase){
	uint64_t value=question->value.u64,step=question->step?question->step:1;
	if(increase){
		if(value>=question->maximum)value=question->maximum;
		else if(step>question->maximum-value)value=question->maximum;
		else value+=step;
	}else{
		if(value<=question->minimum)value=question->minimum;
		else if(step>value-question->minimum)value=question->minimum;
		else value-=step;
	}
	question->value.u64=value;
	question->changed=true;
	return EFI_SUCCESS;
}

static efi_status submit_validate(efi_hii_browser_session*session,const efi_hii_ifr_form*form){
	efi_hii_ifr_eval eval=eval_init(session,NULL);
	eval.form=form;
	efi_status status=efi_hii_ifr_form_problem(&eval,form,true);
	if(status!=EFI_SUCCESS)return status;
	for(list*l=list_first(form->questions);l;l=list_next(l)){
		efi_hii_ifr_question*question=container_of(l,efi_hii_ifr_question,node);
		efi_hii_ifr_display_state state=efi_hii_ifr_question_state(&eval,question);
		if(state==EFI_HII_IFR_DISPLAY_SUPPRESS||state==EFI_HII_IFR_DISPLAY_DISABLE)continue;
		status=efi_hii_ifr_question_problem(&eval,question,true);
		if(status!=EFI_SUCCESS)return status;
		if(question->flags&EFI_IFR_FLAG_READ_ONLY)continue;
		if(question->opcode==EFI_IFR_NUMERIC_OP){
			if(question->value.u64<question->minimum||question->value.u64>question->maximum||
				(question->value.u64-question->minimum)%(question->step?question->step:1))return EFI_INVALID_PARAMETER;
		}else if(question->opcode==EFI_IFR_ONE_OF_OP){
			bool found=false;
			for(list*o=list_first(question->options);o;o=list_next(o)){
				efi_hii_ifr_option*option=container_of(o,efi_hii_ifr_option,node);
				if(option_value(option,question->value.u64,question->width))found=true;
			}
			if(!found)return EFI_INVALID_PARAMETER;
		}else if(question->text){
			size_t units=question->width/sizeof(char16),length=0;
			while(length<units&&question->text[length])length++;
			if(length<question->min_units||length+1>units)return EFI_INVALID_PARAMETER;
		}else if(question->opcode==EFI_IFR_ORDERED_LIST_OP){
			if(!question->buffer||!question->width||
				question->buffer_size!=(size_t)question->max_units*question->width)
				return EFI_INVALID_PARAMETER;
			if(question->extra_flags&EFI_IFR_UNIQUE_SET){
				for(size_t i=0;i<question->max_units;i++)for(size_t j=i+1;j<question->max_units;j++)
					if(!memcmp(question->buffer+i*question->width,question->buffer+j*question->width,question->width))
						return EFI_INVALID_PARAMETER;
			}
		}
	}
	return EFI_SUCCESS;
}

static efi_status submit_validate_set(efi_hii_browser_session*session){
	for(list*l=list_first(session->set->forms);l;l=list_next(l)){
		efi_status status=submit_validate(session,container_of(l,efi_hii_ifr_form,node));
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

static efi_hii_ifr_form*question_form(efi_hii_ifr_set*set,const efi_hii_ifr_question*question){
	for(list*f=list_first(set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q))
			if(container_of(q,efi_hii_ifr_question,node)==question)return form;
	}
	return NULL;
}

static size_t question_index(const efi_hii_ifr_form*form,const efi_hii_ifr_question*question){
	size_t index=0;
	for(list*l=list_first(form->questions);l;l=list_next(l),index++)
		if(container_of(l,efi_hii_ifr_question,node)==question)return index;
	return 0;
}

static efi_status apply_key(
	efi_provider_call*call,efi_hii_browser_session*session,const efi_key_data*key
){
	efi_status status=EFI_UNSUPPORTED;
	uint16_t scan=key->key.scan_code;
	char16 character=key->key.unicode_char;
	bool changed=false;
	mutex_lock_uninterruptible(&session->lock);
	efi_hii_ifr_form*form=session->form;
	cursor_normalize(session);
	efi_hii_ifr_question*question=question_at(form,session->cursor);
	if(scan==SCAN_ESC){
		status=browser_discard(session,NULL);
		if(status!=EFI_SUCCESS){
			mutex_unlock(&session->lock);
			return status;
		}
		session->request=EFI_BROWSER_ACTION_REQUEST_EXIT;
		mutex_unlock(&session->lock);
		return callback_start(call,session,EFI_BROWSER_ACTION_FORM_CLOSE);
	}
	if(scan==SCAN_F10){
		status=submit_validate_set(session);
		if(status==EFI_SUCCESS){
			session->request=EFI_BROWSER_ACTION_REQUEST_SUBMIT;
			session->submit_close=true;
			session->submit_form=NULL;
			session->submit_question=NULL;
			mutex_unlock(&session->lock);
			status=efi_hii_browser_storage_start(call,session,true,NULL,NULL);
			if(status==EFI_SUCCESS)return browser_submit_done(call,session);
			if(!efi_provider_call_pending(call))__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
			return status;
		}
		mutex_unlock(&session->lock);
		return status;
	}
	if(!question||!question_visible(session,question)){
		mutex_unlock(&session->lock);
		return EFI_NOT_READY;
	}
	efi_ifr_type_value before=question->value;
	bool before_changed=question->changed;
	size_t before_size=0;
	uint8_t*before_buffer=NULL;
	if(callback_question(question)&&(question->buffer||question->text)){
		before_size=question_size(question);
		before_buffer=malloc(before_size);
		if(!before_buffer){
			mutex_unlock(&session->lock);
			return EFI_OUT_OF_RESOURCES;
		}
		memcpy(before_buffer,question_value(question),before_size);
	}
	if(scan==SCAN_UP){
		cursor_move(session,false);
		status=EFI_SUCCESS;
	}else if(scan==SCAN_DOWN){
		cursor_move(session,true);
		status=EFI_SUCCESS;
	}else if(scan==SCAN_F9){
		status=questions_reset(session,form);
		if(status==EFI_SUCCESS)cursor_normalize(session);
	}else if(character==CHAR_CARRIAGE_RETURN||scan==SCAN_F2){
		if(question->opcode==EFI_IFR_REF_OP){
			efi_hii_ifr_form*next=question->navigation?
				form_find(session->set,question->navigation):NULL;
			efi_hii_ifr_question*target=question->navigation_question?
				efi_hii_ifr_question_find(session->set,question->navigation_question):NULL;
			if(!next&&target)next=question_form(session->set,target);
			if(!next||!question_count(next))status=EFI_NOT_FOUND;
			else{
				session->navigation_form=next;
				session->navigation_cursor=target?question_index(next,target):0;
				mutex_unlock(&session->lock);
				return callback_start(call,session,EFI_BROWSER_ACTION_FORM_CLOSE);
			}
		}else if(question->opcode==EFI_IFR_ACTION_OP){
			question->changed=true;
			status=EFI_SUCCESS;
			changed=true;
		}else if(question->opcode==EFI_IFR_ONE_OF_OP){
			status=cycle_one_of(question,true);
			changed=status==EFI_SUCCESS;
		}else status=EFI_UNSUPPORTED;
	}else if(character==CHAR_BACKSPACE){
		if(!question_editable(session,question)||(question->flags&EFI_IFR_FLAG_READ_ONLY))
			status=EFI_ACCESS_DENIED;
		else status=text_backspace(question),changed=status==EFI_SUCCESS;
	}else if(scan==SCAN_LEFT||scan==SCAN_RIGHT){
		if(question->opcode!=EFI_IFR_ONE_OF_OP)status=EFI_UNSUPPORTED;
		else if(!question_editable(session,question)||(question->flags&EFI_IFR_FLAG_READ_ONLY))
			status=EFI_ACCESS_DENIED;
		else status=cycle_one_of(question,scan==SCAN_RIGHT),changed=status==EFI_SUCCESS;
	}else if(!question_editable(session,question)||(question->flags&EFI_IFR_FLAG_READ_ONLY)){
		status=EFI_ACCESS_DENIED;
	}else if(character==' '&&question->opcode==EFI_IFR_CHECKBOX_OP){
		question->value.b=!question->value.b;
		question->changed=true;
		status=EFI_SUCCESS;
		changed=true;
	}else if(character==' '&&question->opcode==EFI_IFR_ONE_OF_OP){
		status=cycle_one_of(question,true);
		changed=status==EFI_SUCCESS;
	}else if(character=='+'&&question->opcode==EFI_IFR_NUMERIC_OP){
		status=numeric_step(question,true);
		changed=status==EFI_SUCCESS;
	}else if(character=='-'&&question->opcode==EFI_IFR_NUMERIC_OP){
		status=numeric_step(question,false);
		changed=status==EFI_SUCCESS;
	}else if(character&&question->text){
		status=insert_text(question,character);
		changed=status==EFI_SUCCESS;
	}
	if(changed){
		question->revision++;
		question_sync(session,question);
	}
	if(session_active(session))cursor_normalize(session);
	mutex_unlock(&session->lock);
	if(status==EFI_SUCCESS&&changed&&callback_question(question)){
		session->callback_action=EFI_BROWSER_ACTION_CHANGING;
		status=callback_begin(call,session,EFI_BROWSER_ACTION_CHANGING,question);
		if(status==EFI_NOT_READY){
			session->callback_before=before;
			session->callback_before_buffer=before_buffer;
			session->callback_before_size=before_size;
			session->callback_before_valid=true;
			session->callback_before_changed=before_changed;
			return status;
		}
		free(before_buffer);
		if(status==EFI_UNSUPPORTED)return EFI_SUCCESS;
		return callback_fail(call,session,status);
	}
	free(before_buffer);
	return status;
}

static void merge_ifr(efi_hii_ifr*session,efi_hii_ifr*parsed,uintn_t driver,uintn_t handle){
	while(parsed->sets){
		container_val(set,list_first(parsed->sets),efi_hii_ifr_set,node);
		set->driver=driver;
		set->hii_handle=handle;
		list_obj_strip(&parsed->sets,&set->node);
		list_obj_add(&session->sets,&set->node);
	}
	session->metadata+=parsed->metadata;
	session->opcodes+=parsed->opcodes;
	memzero(parsed,sizeof(*parsed));
}

static void browser_tokens_clear(efi_hii_browser_session*session){
	efi_provider_instance*instance=efi_provider_call_get(
		session->hii->domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
	);
	if(!instance)return;
	for(list*sets=list_first(session->ifr.sets);sets;sets=list_next(sets)){
		container_val(set,sets,efi_hii_ifr_set,node);
		for(list*forms=list_first(set->forms);forms;forms=list_next(forms)){
			container_val(form,forms,efi_hii_ifr_form,node);
			for(list*questions=list_first(form->questions);questions;questions=list_next(questions)){
				container_val(question,questions,efi_hii_ifr_question,node);
				if(question->browser_token){
					(void)efi_hii_browser_string_write(session->hii,set->hii_handle,
						&question->browser_token,L"",1);
					question->browser_token=0;
				}
			}
		}
	}
	efi_provider_call_put(session->hii->domain,instance);
}

static efi_status browser_wait_key(
	efi_hii_browser_session*session,efi_input_state*input,efi_key_data*key
){
	bool warned=false;
	for(;;){
		if(!session_active(session))return EFI_ABORTED;
		if(pop_queued_key(session,key))return EFI_SUCCESS;
		if(!efi_event_live(session->hii->domain))return EFI_ABORTED;
		uint64_t generation=0;
		if(input){
			generation=__atomic_load_n(&input->key_generation,__ATOMIC_ACQUIRE);
			efi_status status=efi_input_keyboard_pop(input,key);
			if(status==EFI_SUCCESS)return EFI_SUCCESS;
			if(status==EFI_DEVICE_ERROR){
				if(!warned){
					log_warn("EFI HII form browser: keyboard queue overflow; waiting for input");
					warned=true;
				}
				continue;
			}
			if(status!=EFI_NOT_READY)return status;
		}
		wait_queue_entry entries[2];
		wait_queue*queues[]={&session->wake,input?&input->worker_wait:NULL};
		int r=wait_queue_prepare_many(entries,queues,input?2:1,0,false);
		if(r)return r==EINTR?EFI_ABORTED:EFI_DEVICE_ERROR;
		if(!session_active(session)){
			wait_queue_cancel_prepared();
			return EFI_ABORTED;
		}
		if(pop_queued_key(session,key)){
			wait_queue_cancel_prepared();
			return EFI_SUCCESS;
		}
		if(input&&__atomic_load_n(&input->key_generation,__ATOMIC_ACQUIRE)!=generation){
			wait_queue_cancel_prepared();
			continue;
		}
		if(input){
			efi_status status=efi_input_keyboard_pop(input,key);
			if(status==EFI_SUCCESS){
				wait_queue_cancel_prepared();
				return EFI_SUCCESS;
			}
			if(status==EFI_DEVICE_ERROR){
				wait_queue_cancel_prepared();
				if(!warned){
					log_warn("EFI HII form browser: keyboard queue overflow; waiting for input");
					warned=true;
				}
				continue;
			}
			if(status!=EFI_NOT_READY){
				wait_queue_cancel_prepared();
				return status;
			}
		}
		r=wait_queue_sleep_prepared();
		if(r==EINTR)return EFI_ABORTED;
		if(r)return EFI_DEVICE_ERROR;
	}
}

static efi_status browser_run(
	efi_provider_call*call,efi_hii_database*hii,efi_hii_browser_session*session
){
	if(__atomic_load_n(&session->closing,__ATOMIC_ACQUIRE))return EFI_ABORTED;
	if(!session->storage_initialized){
		session->storage_initialized=true;
		efi_status status=efi_hii_browser_storage_start(call,session,false,NULL,NULL);
		if(status!=EFI_SUCCESS){
			if(!efi_provider_call_pending(call))__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
			return status;
		}
		status=questions_load(session,session->set);
		if(status!=EFI_SUCCESS)return status;
		session_ready(session);
	}
	efi_input_state*input=efi_provider_state(hii->domain,EFI_PROVIDER_INPUT);
	if(input){
		efi_status status=efi_input_worker_ensure(input);
		if(status!=EFI_SUCCESS){
			__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
			return status;
		}
	}
	if(!session->callbacks_started){
		session->callbacks_started=true;
		efi_status status=callback_start(call,session,EFI_BROWSER_ACTION_FORM_OPEN);
		if(status!=EFI_SUCCESS)return status;
	}
	while(session_active(session)){
		if(!efi_event_live(hii->domain))return EFI_ABORTED;
		efi_key_data key;
		efi_status status=browser_wait_key(session,input,&key);
		if(status!=EFI_SUCCESS){
			if(!session_active(session))break;
			return status;
		}
		status=apply_key(call,session,&key);
		if(call&&efi_provider_call_pending(call))return EFI_NOT_READY;
		if(status!=EFI_SUCCESS&&!session_active(session))
			return status;
	}
	return __atomic_load_n(&session->closing,__ATOMIC_ACQUIRE)?EFI_ABORTED:EFI_SUCCESS;
}

typedef struct efi_hii_browser_call{
	efi_hii_browser_session*session;
	uintn_t request;
}efi_hii_browser_call;

static void browser_call_release(efi_domain*domain,void*data,void*context){
	(void)domain;
	efi_form_browser_state*state=data;
	efi_hii_browser_call*operation=context;
	if(operation){
		browser_tokens_clear(operation->session);
		session_restore(state,operation->session);
		session_release(operation->session);
		free(operation);
	}
}

static efi_status browser_call_resume(
	efi_provider_call*call,void*data,void*context,efi_status status
){
	efi_form_browser_state*state=data;
	efi_hii_database*hii=state->hii;
	efi_hii_browser_call*operation=context;
	if(operation->session->storage){
		bool routing=efi_hii_browser_storage_routing(operation->session);
		status=efi_hii_browser_storage_resume(call,operation->session,status);
		if(status!=EFI_SUCCESS){
			bool pending=efi_provider_call_pending(call);
			if(routing&&!pending&&status!=EFI_ABORTED)operation->session->retryable=true;
			if(routing&&!pending&&status!=EFI_ABORTED){
				efi_console_state*console=efi_provider_state(hii->domain,EFI_PROVIDER_CONSOLE);
				if(console&&console->standard_output){
					static const char message[]="\r\nConfiguration submit failed\r\n";
					mutex_lock_uninterruptible(&console->standard_output->text_lock);
					(void)efi_console_write_bytes(console->standard_output,message,sizeof(message)-1);
					mutex_unlock(&console->standard_output->text_lock);
				}
			}
			if(!pending)__atomic_store_n(&operation->session->active,false,__ATOMIC_RELEASE);
			return status;
		}
		if(routing){
			status=browser_submit_done(call,operation->session);
			if(status!=EFI_SUCCESS)return status;
		}else{
			status=questions_load(operation->session,operation->session->set);
			if(status!=EFI_SUCCESS)return status;
			session_ready(operation->session);
		}
	}
	if(operation->session->callback_question){
		status=callback_resume(call,operation->session,status);
		if(status!=EFI_SUCCESS)return status;
	}
	status=browser_run(call,hii,operation->session);
	if(status==EFI_SUCCESS&&operation->request&&mm_copy_to_user(
		hii->domain->mm,operation->request,&operation->session->request,sizeof(efi_browser_action_request)
	))return EFI_INVALID_PARAMETER;
	return status;
}

static const efi_provider_continuation_ops browser_call_ops={
	.resume=browser_call_resume,
	.release=browser_call_release,
};

static efi_status send_form(
	efi_provider_call*call,efi_form_browser_state*state,const uint64_t*args
){
	efi_hii_database*hii=state->hii;
	mm_struct*mm=hii->domain->mm;
	if(args[0]!=state->interface||!args[1]||!args[2]||args[2]>32||
		args[2]>SIZE_MAX/sizeof(uintn_t)||(!args[3]&&args[4]))return EFI_INVALID_PARAMETER;
	size_t count=(size_t)args[2],handles_size=count*sizeof(uintn_t);
	if(!efi_provider_user_range(mm,args[1],handles_size,VM_READ))return EFI_INVALID_PARAMETER;
	if(args[3]&&!efi_provider_user_range(mm,args[3],sizeof(efi_guid),VM_READ))
		return EFI_INVALID_PARAMETER;
	if(args[5]){
		efi_screen_descriptor dimensions;
		if(!efi_provider_user_range(mm,args[5],sizeof(dimensions),VM_READ)||
			mm_copy_from_user(mm,&dimensions,args[5],sizeof(dimensions)))return EFI_INVALID_PARAMETER;
	}
	if(args[6]&&!efi_provider_user_range(mm,args[6],sizeof(efi_browser_action_request),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_guid formset={0};
	if(args[3]&&mm_copy_from_user(mm,&formset,args[3],sizeof(formset)))return EFI_INVALID_PARAMETER;
	efi_hii_browser_session*session=zalloc(sizeof(*session));
	if(!session)return EFI_OUT_OF_RESOURCES;
	session->refs=1;
	session->hii=hii;
	session->domain=hii->domain;
	mutex_init(&session->lock,"efi-form-browser");
	session->wake=(wait_queue)wait_queue_initiator("efi-form-browser-wake");
	efi_provider_instance*hii_instance=efi_provider_call_get(
		hii->domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
	);
	if(!hii_instance){
		session_release(session);
		return EFI_NOT_READY;
	}
	efi_status status=EFI_SUCCESS;
	for(size_t i=0;i<count;i++){
		uintn_t handle=0;
		if(mm_copy_from_user(mm,&handle,args[1]+i*sizeof(uintn_t),sizeof(handle))){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		efi_hii_list*record=efi_hii_list_find(hii,handle);
		if(!record||!record->live){
			status=EFI_INVALID_PARAMETER;
			break;
		}
		efi_hii_ifr parsed={0};
		status=efi_hii_ifr_parse(record->bytes,record->size,&parsed);
		if(status!=EFI_SUCCESS){
			efi_hii_ifr_free(&parsed);
			break;
		}
		merge_ifr(&session->ifr,&parsed,record->driver,record->handle);
	}
	efi_provider_call_put(hii->domain,hii_instance);
	if(status==EFI_SUCCESS)status=select_form(session,args[3]?&formset:NULL,args[4]);
	if(status!=EFI_SUCCESS)goto done;
	session->storage_enabled=call!=NULL;
	if(session->storage_enabled)__atomic_store_n(&session->ready,false,__ATOMIC_RELEASE);
	if(args[6]){
		efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
		if(mm_copy_to_user(mm,args[6],&request,sizeof(request))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=session_install(state,session,call);
	if(status!=EFI_SUCCESS)goto done;
	efi_hii_browser_call*operation=NULL;
	if(call){
		operation=zalloc(sizeof(*operation));
		if(!operation){
			if(session->parent)session_restore(state,session);
			else efi_hii_browser_clear(state);
			status=EFI_OUT_OF_RESOURCES;
			goto done;
		}
		operation->session=session;
		operation->request=args[6];
		session_get(session);
		status=efi_provider_call_bind(call,&browser_call_ops,operation);
		if(status!=EFI_SUCCESS){
			session_release(session);
			free(operation);
			if(session->parent)session_restore(state,session);
			else efi_hii_browser_clear(state);
			goto done;
		}
	}
	status=browser_run(call,hii,session);
	if(status==EFI_NOT_READY&&call&&efi_provider_call_pending(call)){
		session_release(session);
		return status;
	}
	if(status==EFI_SUCCESS&&args[6]&&mm_copy_to_user(mm,args[6],&session->request,sizeof(session->request)))
		status=EFI_INVALID_PARAMETER;
	session_release(session);
	return status;
done:
	session_release(session);
	return status;
}

static efi_status user_string(mm_struct*mm,uintn_t address,char16**text){
	if(!address)return EFI_INVALID_PARAMETER;
	char16*value=calloc(EFI_HII_BROWSER_STRING_UNIT_LIMIT+1,sizeof(*value));
	if(!value)return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<EFI_HII_BROWSER_STRING_UNIT_LIMIT;i++){
		size_t offset=i*sizeof(*value);
		if(address>UINTN_MAX-offset||
			mm_copy_from_user(mm,value+i,address+offset,sizeof(*value))){
			free(value);
			return EFI_INVALID_PARAMETER;
		}
		if(!value[i]){
			*text=value;
			return EFI_SUCCESS;
		}
	}
	free(value);
	return EFI_INVALID_PARAMETER;
}

static efi_hii_ifr_store*browser_store(
	efi_hii_browser_session*session,bool has_guid,const efi_guid*guid,const char16*name
){
	for(list*l=list_first(session->set->stores);l;l=list_next(l)){
		efi_hii_ifr_store*store=container_of(l,efi_hii_ifr_store,node);
		if(has_guid&&memcmp(&store->guid,guid,sizeof(*guid)))continue;
		if(name&&store->name&&wcscmp(store->name,name))continue;
		if(name&&!store->name&&store->kind==EFI_HII_VARSTORE_NAME_VALUE)continue;
		return store;
	}
	return NULL;
}

static efi_status append_hex(efi_hii_config_buffer*buffer,uintn_t value){
	char16 text[sizeof(value)*2];
	size_t count=0;
	static const char16 digits[]=L"0123456789abcdef";
	do{
		text[ARRAY_SIZE(text)-++count]=digits[value&15];
		value>>=4;
	}while(value);
	return efi_hii_config_append(buffer,text+ARRAY_SIZE(text)-count,count);
}

static efi_status question_stage(efi_hii_ifr_question*question,efi_hii_ifr_store*store){
	if(question->store!=store->id)return EFI_SUCCESS;
	size_t width=question_size(question);
	size_t store_size=store->size;
	if(!width)return EFI_SUCCESS;
	if(!store->data)return EFI_NOT_READY;
	if(question->offset>store_size||width>store_size-question->offset)return EFI_DEVICE_ERROR;
	uint8_t*target=store->data+question->offset;
	if(question->text)memcpy(target,question->text,width);
	else if(question->buffer)memcpy(target,question->buffer,width);
	else memcpy(target,&question->value,MIN(width,sizeof(question->value)));
	return EFI_SUCCESS;
}

static efi_status store_request(efi_hii_config_buffer*request,const efi_hii_ifr_store*store){
	efi_status status=efi_hii_config_append(request,L"OFFSET=",7);
	if(status==EFI_SUCCESS)status=append_hex(request,0);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(request,L"&WIDTH=",7);
	if(status==EFI_SUCCESS)status=append_hex(request,store->size);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(request,L"&VALUE=",7);
	static const char16 digits[]=L"0123456789abcdef";
	for(size_t i=store->size;status==EFI_SUCCESS&&i;i--){
		uint8_t byte=store->data[i-1];
		char16 text[]={digits[byte>>4],digits[byte&15]};
		status=efi_hii_config_append(request,text,ARRAY_SIZE(text));
	}
	return status;
}

static bool commit_selected(
	const efi_hii_ifr_form*form,const efi_hii_ifr_question*question,
	const efi_hii_ifr_form*only_form,const efi_hii_ifr_question*only_question
){
	return (!only_form||form==only_form)&&(!only_question||question==only_question);
}

static efi_status browser_commit(
	efi_hii_browser_session*session,efi_hii_ifr_form*only_form,efi_hii_ifr_question*only_question
){
	efi_hii_ifr_eval eval=eval_init(session,NULL);
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			if(!commit_selected(form,question,only_form,only_question))continue;
			efi_hii_ifr_store*store=question->store?
				efi_hii_ifr_store_find(session->set,question->store):NULL;
			if(question->changed&&store&&store->kind!=EFI_HII_VARSTORE_EFI&&!session->storage_enabled)
				return EFI_UNSUPPORTED;
		}
	}
	for(list*l=list_first(session->set->stores);l;l=list_next(l)){
		container_val(store,l,efi_hii_ifr_store,node);
		if(store->kind!=EFI_HII_VARSTORE_EFI)continue;
		bool selected=!only_form&&!only_question;
		for(list*f=list_first(session->set->forms);f&&!selected;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question->store==store->id&&commit_selected(form,question,only_form,only_question)){
					selected=true;
					break;
				}
			}
		}
		if(!selected)continue;
		if(!store->data){
			efi_status status=store_prepare(session,store);
			if(status!=EFI_SUCCESS)return status;
		}
		uint8_t*staged=malloc(store->size);
		if(!staged)return EFI_OUT_OF_RESOURCES;
		memcpy(staged,store->data,store->size);
		efi_hii_ifr_store shadow=*store;
		shadow.data=staged;
		efi_status status=EFI_SUCCESS;
		for(list*f=list_first(session->set->forms);f&&status==EFI_SUCCESS;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			eval.form=form;
			for(list*q=list_first(form->questions);q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question->store!=store->id||!commit_selected(form,question,only_form,only_question))continue;
				efi_hii_ifr_display_state state=efi_hii_ifr_question_state(&eval,question);
				if(state==EFI_HII_IFR_DISPLAY_SUPPRESS||state==EFI_HII_IFR_DISPLAY_DISABLE)continue;
				status=question_stage(question,&shadow);
				if(status!=EFI_SUCCESS)break;
			}
		}
		efi_hii_config_buffer request={0};
		if(status==EFI_SUCCESS)status=store_request(&request,&shadow);
		if(status==EFI_SUCCESS)status=efi_hii_config_variable_write(
			session->hii,store,request.text,request.units,staged,store->size
		);
		if(request.text)crypto_memzero(request.text,request.units*sizeof(char16));
		free(request.text);
		if(status==EFI_SUCCESS)memcpy(store->data,staged,store->size);
		crypto_memzero(staged,store->size);
		free(staged);
		if(status!=EFI_SUCCESS)return status;
		store->loaded=true;
		for(list*f=list_first(session->set->forms);f;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question->store==store->id&&commit_selected(form,question,only_form,only_question))
					question->changed=false;
			}
		}
	}
	return EFI_SUCCESS;
}

static efi_status browser_submit_done(efi_provider_call*call,efi_hii_browser_session*session){
	mutex_lock_uninterruptible(&session->lock);
	efi_status status=browser_commit(session,session->submit_form,session->submit_question);
	efi_browser_action_request request=session->request;
	mutex_unlock(&session->lock);
	if(status!=EFI_SUCCESS){
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		return status;
	}
	if(request!=EFI_BROWSER_ACTION_REQUEST_QUESTION_APPLY)
		return callback_start(call,session,EFI_BROWSER_ACTION_SUBMITTED);
	return EFI_SUCCESS;
}

typedef struct browser_discard_snapshot{
	struct browser_discard_snapshot*next;
	efi_hii_ifr_question*question;
	efi_ifr_type_value value;
	uint64_t revision;
	bool changed;
	size_t size;
	uint8_t data[];
}browser_discard_snapshot;

static efi_status browser_discard(efi_hii_browser_session*session,efi_hii_ifr_form*only_form){
	browser_discard_snapshot*snapshots=NULL;
	efi_status status=EFI_SUCCESS;
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			size_t size=(question->text||question->buffer)?question_size(question):0;
			browser_discard_snapshot*snapshot=malloc(sizeof(*snapshot)+size);
			if(!snapshot){status=EFI_OUT_OF_RESOURCES;goto done;}
			*snapshot=(browser_discard_snapshot){
				.next=snapshots,.question=question,.value=question->value,
				.revision=question->revision,.changed=question->changed,.size=size,
			};
			if(size)memcpy(snapshot->data,question_value(question),size);
			snapshots=snapshot;
		}
	}
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		if(only_form&&form!=only_form)continue;
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			efi_hii_ifr_question*question=container_of(q,efi_hii_ifr_question,node);
			status=question_load(session,question);
			if(status!=EFI_SUCCESS)goto done;
			question_sync(session,question);
		}
	}
done:
	while(snapshots){
		browser_discard_snapshot*snapshot=snapshots;
		snapshots=snapshot->next;
		if(status!=EFI_SUCCESS){
			snapshot->question->value=snapshot->value;
			snapshot->question->revision=snapshot->revision;
			snapshot->question->changed=snapshot->changed;
			if(snapshot->size)memcpy(question_value(snapshot->question),snapshot->data,snapshot->size);
		}
		free(snapshot);
	}
	return status;
}

static efi_status browser_request(
	efi_provider_call*call,efi_hii_browser_session*session,
	efi_browser_action_request request,efi_hii_ifr_question*question
){
	bool submit=request==EFI_BROWSER_ACTION_REQUEST_SUBMIT||
		request==EFI_BROWSER_ACTION_REQUEST_FORM_SUBMIT_EXIT||
		request==EFI_BROWSER_ACTION_REQUEST_FORM_APPLY||
		request==EFI_BROWSER_ACTION_REQUEST_QUESTION_APPLY;
	bool discard=request==EFI_BROWSER_ACTION_REQUEST_EXIT||request==EFI_BROWSER_ACTION_REQUEST_RESET||
		request==EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT||request==EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD;
	bool form=request==EFI_BROWSER_ACTION_REQUEST_FORM_SUBMIT_EXIT||
		request==EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT||
		request==EFI_BROWSER_ACTION_REQUEST_FORM_APPLY||request==EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD||
		request==EFI_BROWSER_ACTION_REQUEST_QUESTION_APPLY;
	bool exit=request==EFI_BROWSER_ACTION_REQUEST_SUBMIT||request==EFI_BROWSER_ACTION_REQUEST_EXIT||
		request==EFI_BROWSER_ACTION_REQUEST_RESET||request==EFI_BROWSER_ACTION_REQUEST_FORM_SUBMIT_EXIT||
		request==EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT;
	mutex_lock_uninterruptible(&session->lock);
	efi_status status=EFI_SUCCESS;
	if(discard)status=browser_discard(session,form?session->form:NULL);
	if(submit){
		status=form?submit_validate(session,session->form):submit_validate_set(session);
		if(status==EFI_SUCCESS){
			session->submit_form=form?session->form:NULL;
			session->submit_question=request==EFI_BROWSER_ACTION_REQUEST_QUESTION_APPLY?question:NULL;
		}
	}
	if(status==EFI_SUCCESS)session->request=request;
	if(submit&&status==EFI_SUCCESS)session->submit_close=exit;
	mutex_unlock(&session->lock);
	if(status!=EFI_SUCCESS){
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		return status;
	}
	if(submit){
		status=efi_hii_browser_storage_start(call,session,true,session->submit_form,session->submit_question);
		if(status==EFI_SUCCESS)return browser_submit_done(call,session);
		if(!efi_provider_call_pending(call))__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		return status;
	}
	if(exit)return callback_start(call,session,EFI_BROWSER_ACTION_FORM_CLOSE);
	return EFI_SUCCESS;
}

static efi_status append_question(efi_hii_config_buffer*buffer,const efi_hii_ifr_question*question,bool first){
	const void*value=question->text?question->text:question->buffer?question->buffer:
		(const void*)&question->value;
	size_t width=question_size(question);
	efi_status status=efi_hii_config_append(buffer,first?L"OFFSET=":L"&OFFSET=",first?7:8);
	if(status==EFI_SUCCESS)status=append_hex(buffer,question->offset);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,L"&WIDTH=",7);
	if(status==EFI_SUCCESS)status=append_hex(buffer,width);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,L"&VALUE=",7);
	for(size_t i=width;status==EFI_SUCCESS&&i;i--){
		static const char16 digits[]=L"0123456789abcdef";
		uint8_t byte=((const uint8_t*)value)[i-1];
		char16 text[]={digits[byte>>4],digits[byte&15]};
		status=efi_hii_config_append(buffer,text,2);
	}
	return status;
}

static efi_status append_name(efi_hii_config_buffer*buffer,const efi_hii_ifr_question*question,bool first){
	static const char16 digits[]=L"0123456789abcdef";
	efi_status status=first?EFI_SUCCESS:efi_hii_config_append(buffer,L"&",1);
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,question->var_name,wcslen(question->var_name));
	if(status==EFI_SUCCESS)status=efi_hii_config_append(buffer,L"=",1);
	if(question->text){
		size_t count=0;
		while(status==EFI_SUCCESS&&count<question->width/sizeof(char16)&&question->text[count]){
			char16 character=question->text[count++];
			char16 value[]={digits[(character>>12)&15],digits[(character>>8)&15],
				digits[(character>>4)&15],digits[character&15]};
			status=efi_hii_config_append(buffer,value,ARRAY_SIZE(value));
		}
	}else{
		const uint8_t*bytes=question_value(question);
		for(size_t i=question_size(question);status==EFI_SUCCESS&&i;i--){
			char16 encoded[]={digits[bytes[i-1]>>4],digits[bytes[i-1]&15]};
			status=efi_hii_config_append(buffer,encoded,ARRAY_SIZE(encoded));
		}
	}
	return status;
}

static efi_status callback_names(efi_hii_browser_session*session,const efi_hii_ifr_store*store,
	const char16*text,size_t units){
	struct name_change{efi_hii_ifr_question*question;size_t start;size_t digits;};
	struct name_change changes[EFI_HII_BROWSER_RANGE_LIMIT];
	size_t count=0,at=0;
	while(at<units){
		if(count==ARRAY_SIZE(changes))return EFI_OUT_OF_RESOURCES;
		size_t start=at;
		while(at<units&&text[at]!='='&&text[at]!='&')at++;
		if(at==start||at==units||text[at]!='=')return EFI_INVALID_PARAMETER;
		efi_hii_ifr_question*found=NULL;
		for(list*f=list_first(session->set->forms);f;f=list_next(f)){
			container_val(form,f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);q;q=list_next(q)){
				container_val(question,q,efi_hii_ifr_question,node);
				if(question->store==store->id&&question->var_name&&wcslen(question->var_name)==at-start&&
					!memcmp(question->var_name,text+start,(at-start)*sizeof(char16)))found=question;
			}
		}
		if(!found)return EFI_NOT_FOUND;
		for(size_t i=0;i<count;i++)if(changes[i].question==found)return EFI_INVALID_PARAMETER;
		start=++at;
		while(at<units&&text[at]!='&'){
			if(efi_hii_config_hex(text[at])<0)return EFI_INVALID_PARAMETER;
			at++;
		}
		size_t digits=at-start;
		if((!digits&&!found->text)||digits>question_size(found)*2||(found->text&&digits%4))return EFI_INVALID_PARAMETER;
		if(found->text&&digits==question_size(found)*2){
			for(size_t i=digits-4;i<digits;i++)if(text[start+i]!='0')return EFI_INVALID_PARAMETER;
		}
		changes[count++]=(struct name_change){found,start,digits};
		if(at<units&&++at==units)return EFI_INVALID_PARAMETER;
	}
	if(!count)return EFI_NOT_FOUND;
	for(size_t index=0;index<count;index++){
		struct name_change*change=&changes[index];
		efi_hii_ifr_question*question=change->question;
		if(question->text){
			memzero(question->text,question->width);
			for(size_t i=0;i<change->digits/4;i++){
				unsigned character=0;
				for(size_t digit=0;digit<4;digit++)character=character*16+
					efi_hii_config_hex(text[change->start+i*4+digit]);
				question->text[i]=character;
			}
		}else{
			efi_hii_config_range range={.value=change->start,.digits=change->digits};
			uint8_t*bytes=question_value(question);
			for(size_t i=0;i<question_size(question);i++)bytes[i]=efi_hii_config_value_byte(text,&range,i);
		}
		question->changed=true;
		question->revision++;
		question_sync(session,question);
	}
	return EFI_SUCCESS;
}

static efi_hii_ifr_question*browser_question_byte(
	efi_hii_browser_session*session,const efi_hii_ifr_store*store,size_t offset,size_t*index
){
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		efi_hii_ifr_form*form=container_of(f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			efi_hii_ifr_question*question=container_of(q,efi_hii_ifr_question,node);
			size_t size=question_size(question);
			if(question->store!=store->id||!size||offset<question->offset||
				offset-question->offset>=size)continue;
			*index=offset-question->offset;
			return question;
		}
	}
	return NULL;
}

static efi_status callback_ranges(
	efi_hii_browser_session*session,const efi_hii_ifr_store*store,const char16*text,size_t units,
	bool apply
){
	if(store->kind==EFI_HII_VARSTORE_NAME_VALUE)return EFI_UNSUPPORTED;
	size_t at=0;
	efi_hii_config_range ranges[EFI_HII_BROWSER_RANGE_LIMIT];
	efi_hii_ifr_question*texts[EFI_HII_BROWSER_RANGE_LIMIT];
	size_t count=0;
	while(at<units){
		if(count==EFI_HII_BROWSER_RANGE_LIMIT)return EFI_OUT_OF_RESOURCES;
		efi_hii_config_range*range=&ranges[count];
		efi_status status=efi_hii_config_range_read(text,units,at,true,range);
		if(status!=EFI_SUCCESS)return status;
		if(range->width>range->digits/2)return EFI_INVALID_PARAMETER;
		if(range->offset>store->size||range->width>store->size-range->offset)return EFI_DEVICE_ERROR;
		for(size_t i=0;i<range->width;i++){
			size_t index=0;
			if(range->offset+i<range->offset||range->offset+i>=store->size)return EFI_DEVICE_ERROR;
			if(!browser_question_byte(session,store,range->offset+i,&index))return EFI_NOT_FOUND;
		}
		count++;
		at=range->end;
	}
	if(!count)return EFI_NOT_FOUND;
	if(!apply)return EFI_SUCCESS;
	size_t text_count=0;
	for(size_t i=0;i<count;i++){
		for(size_t j=0;j<ranges[i].width;j++){
			size_t index=0;
			efi_hii_ifr_question*question=browser_question_byte(session,store,ranges[i].offset+j,&index);
			uint8_t*value=question->text?(void*)question->text:question->buffer?question->buffer:
				(void*)&question->value;
			value[index]=efi_hii_config_value_byte(text,&ranges[i],j);
			question->changed=true;
			question->revision++;
			question_sync(session,question);
			if(question->text){
				bool found=false;
				for(size_t n=0;n<text_count;n++)if(texts[n]==question)found=true;
				if(!found){
					if(text_count==EFI_HII_BROWSER_RANGE_LIMIT)return EFI_OUT_OF_RESOURCES;
					texts[text_count++]=question;
				}
			}
		}
	}
	for(size_t i=0;i<text_count;i++){
		texts[i]->text[texts[i]->width/sizeof(char16)-1]=0;
		question_sync(session,texts[i]);
	}
	return EFI_SUCCESS;
}

static efi_status browser_callback(efi_form_browser_state*state,const uint64_t*args){
	efi_hii_database*hii=state->hii;
	mm_struct*mm=hii->domain->mm;
	efi_hii_browser_session*session=session_get_active(state);
	if(!session)return EFI_NOT_READY;
	if(!args[1]||!args[2]){
		session_release(session);
		return EFI_INVALID_PARAMETER;
	}
	uintn_t capacity=0;
	if(mm_copy_from_user(mm,&capacity,args[1],sizeof(capacity)))goto invalid;
	bool has_guid=args[4]!=0;
	efi_guid guid={0};
	char16*name=NULL;
	if(has_guid&&mm_copy_from_user(mm,&guid,args[4],sizeof(guid)))goto invalid;
	if(args[5]){
		efi_status status=user_string(mm,args[5],&name);
		if(status!=EFI_SUCCESS){
			session_release(session);
			return status;
		}
	}
	mutex_lock_uninterruptible(&session->lock);
	efi_hii_ifr_store*store=browser_store(session,has_guid,&guid,name);
	efi_status status=store?EFI_SUCCESS:EFI_NOT_FOUND;
	if(status==EFI_SUCCESS&&args[3]){
		efi_hii_config_buffer body={0};
		bool first=true;
		for(list*f=list_first(session->set->forms);status==EFI_SUCCESS&&f;f=list_next(f)){
			efi_hii_ifr_form*form=container_of(f,efi_hii_ifr_form,node);
			for(list*q=list_first(form->questions);status==EFI_SUCCESS&&q;q=list_next(q)){
				efi_hii_ifr_question*question=container_of(q,efi_hii_ifr_question,node);
				size_t width=question_size(question);
				size_t store_size=store->size;
				if(question->store!=store->id||!width||question->offset>store_size||
					width>store_size-question->offset)continue;
				if(store->kind==EFI_HII_VARSTORE_NAME_VALUE&&!question_first_name(session,question))continue;
				status=store->kind==EFI_HII_VARSTORE_NAME_VALUE?
					append_name(&body,question,first):append_question(&body,question,first);
				first=false;
			}
		}
		if(status==EFI_SUCCESS&&first)status=EFI_NOT_FOUND;
		if(status==EFI_SUCCESS){
			size_t needed=(body.units+1)*sizeof(char16);
			if(capacity>=needed&&mm_copy_to_user(
				mm,args[2],body.text,(body.units+1)*sizeof(char16)
			))status=EFI_INVALID_PARAMETER;
			if(status==EFI_SUCCESS&&capacity<needed)status=EFI_BUFFER_TOO_SMALL;
			if(status==EFI_SUCCESS||status==EFI_BUFFER_TOO_SMALL){
				if(mm_copy_to_user(mm,args[1],&needed,sizeof(needed)))status=EFI_INVALID_PARAMETER;
			}
		}
		if(body.text)crypto_memzero(body.text,body.units*sizeof(char16));
		free(body.text);
	}else if(status==EFI_SUCCESS){
		char16*body=NULL;
		size_t units=0;
		status=efi_hii_config_read(hii,args[2],&body,&units);
		if(status==EFI_SUCCESS)status=store->kind==EFI_HII_VARSTORE_NAME_VALUE?
			callback_names(session,store,body,units):callback_ranges(session,store,body,units,true);
		if(body)crypto_memzero(body,units*sizeof(char16));
		free(body);
	}
	mutex_unlock(&session->lock);
	free(name);
	session_release(session);
	return status;
invalid:
	session_release(session);
	return EFI_INVALID_PARAMETER;
}

efi_status efi_hii_browser_method(
	efi_provider_call*call,efi_form_browser_state*state,unsigned method,const uint64_t*args
){
	if(method==EFI_FORM_BROWSER_SEND_FORM)return send_form(call,state,args);
	if(method==EFI_FORM_BROWSER_BROWSER_CALLBACK)return browser_callback(state,args);
	return EFI_UNSUPPORTED;
}

efi_status efi_hii_browser_key(efi_form_browser_state*state,const efi_key_data*key){
	if(!state||!key)return EFI_NOT_READY;
	efi_hii_browser_session*session=session_get_active(state);
	if(!session)return EFI_NOT_READY;
	efi_status status=queue_key(session,key);
	session_release(session);
	if(status==EFI_SUCCESS){
		efi_input_state*input=efi_provider_state(state->domain,EFI_PROVIDER_INPUT);
		if(input)efi_input_wake_waiters(input);
	}
	return status;
}

bool efi_hii_browser_ready(efi_form_browser_state*state){
	efi_hii_browser_session*session=state?session_peek(state):NULL;
	bool ready=session&&__atomic_load_n(&session->ready,__ATOMIC_ACQUIRE);
	if(session)session_release(session);
	return ready;
}

efi_browser_action_request efi_hii_browser_request(efi_form_browser_state*state){
	efi_hii_browser_session*session=state?session_peek(state):NULL;
	efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
	if(session){
		mutex_lock_uninterruptible(&session->lock);
		request=session->request;
		mutex_unlock(&session->lock);
	}
	if(session)session_release(session);
	return request;
}
