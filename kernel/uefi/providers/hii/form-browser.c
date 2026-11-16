/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"form-browser-private.h"
#include"config-private.h"
#include"../input/input-private.h"
#include"../call-private.h"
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
	return store&&store->kind==EFI_HII_VARSTORE_EFI;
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

static efi_status browser_commit(efi_hii_browser_session*session);

static void session_get(efi_hii_browser_session*session){
	__atomic_add_fetch(&session->refs,1,__ATOMIC_ACQ_REL);
}

static void session_release(efi_hii_browser_session*session){
	if(__atomic_sub_fetch(&session->refs,1,__ATOMIC_ACQ_REL))return;
	efi_hii_ifr_free(&session->ifr);
	free(session);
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

static efi_status session_install(efi_form_browser_state*state,efi_hii_browser_session*session){
	mutex_lock_uninterruptible(&state->lock);
	efi_hii_browser_session*previous=state->session;
	if(previous&&session_active(previous)){
		mutex_unlock(&state->lock);
		return EFI_ACCESS_DENIED;
	}
	session_get(session);
	state->session=session;
	mutex_unlock(&state->lock);
	if(previous)session_release(previous);
	return EFI_SUCCESS;
}

static efi_status question_reset(efi_hii_browser_session*session,efi_hii_ifr_question*question){
	efi_status status=question_default_apply(
		session,question,EFI_HII_DEFAULT_CLASS_STANDARD
	);
	question->changed=false;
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
	if(!store||store->kind==EFI_HII_VARSTORE_NAME_VALUE||!store->data||!store->loaded||
		!width||question->offset>store->size||width>store->size-question->offset){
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

static efi_status questions_load(efi_hii_browser_session*session,efi_hii_ifr_set*set){
	for(list*l=list_first(set->stores);l;l=list_next(l)){
		container_val(store,l,efi_hii_ifr_store,node);
		efi_status status=store_prepare(session,store);
		if(status!=EFI_SUCCESS)return status;
	}
	for(list*f=list_first(set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			efi_status status=question_load(session,container_of(q,efi_hii_ifr_question,node));
			if(status!=EFI_SUCCESS)return status;
		}
	}
	return EFI_SUCCESS;
}

void efi_hii_browser_clear(efi_form_browser_state*state){
	mutex_lock_uninterruptible(&state->lock);
	efi_hii_browser_session*session=state->session;
	state->session=NULL;
	if(session){
		__atomic_store_n(&session->closing,true,__ATOMIC_RELEASE);
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
	}
	mutex_unlock(&state->lock);
	if(session)session_release(session);
}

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
	__atomic_store_n(&session->ready,true,__ATOMIC_RELEASE);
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

static efi_status apply_key(efi_hii_browser_session*session,const efi_key_data*key){
	efi_status status=EFI_UNSUPPORTED;
	uint16_t scan=key->key.scan_code;
	char16 character=key->key.unicode_char;
	mutex_lock_uninterruptible(&session->lock);
	efi_hii_ifr_form*form=session->form;
	cursor_normalize(session);
	efi_hii_ifr_question*question=question_at(form,session->cursor);
	if(scan==SCAN_ESC){
		session->request=EFI_BROWSER_ACTION_REQUEST_EXIT;
		__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		status=EFI_SUCCESS;
		goto done;
	}
	if(scan==SCAN_F10){
		status=submit_validate_set(session);
		if(status==EFI_SUCCESS)status=browser_commit(session);
		if(status==EFI_SUCCESS){
			session->request=EFI_BROWSER_ACTION_REQUEST_SUBMIT;
			__atomic_store_n(&session->active,false,__ATOMIC_RELEASE);
		}
		goto done;
	}
	if(!question||!question_visible(session,question)){
		status=EFI_NOT_READY;
		goto done;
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
				session->form=next;
				session->cursor=target?question_index(next,target):0;
				cursor_normalize(session);
				status=question_visible_at(session,session->cursor)?EFI_SUCCESS:EFI_NOT_FOUND;
			}
		}else if(question->opcode==EFI_IFR_ACTION_OP){
			question->changed=true;
			status=EFI_SUCCESS;
		}else if(question->opcode==EFI_IFR_ONE_OF_OP)status=cycle_one_of(question,true);
		else status=EFI_UNSUPPORTED;
	}else if(character==CHAR_BACKSPACE){
		if(!question_editable(session,question)||(question->flags&EFI_IFR_FLAG_READ_ONLY))
			status=EFI_ACCESS_DENIED;
		else status=text_backspace(question);
	}else if(scan==SCAN_LEFT||scan==SCAN_RIGHT){
		if(question->opcode!=EFI_IFR_ONE_OF_OP)status=EFI_UNSUPPORTED;
		else if(!question_editable(session,question)||(question->flags&EFI_IFR_FLAG_READ_ONLY))
			status=EFI_ACCESS_DENIED;
		else status=cycle_one_of(question,scan==SCAN_RIGHT);
	}else if(!question_editable(session,question)||(question->flags&EFI_IFR_FLAG_READ_ONLY)){
		status=EFI_ACCESS_DENIED;
	}else if(character==' '&&question->opcode==EFI_IFR_CHECKBOX_OP){
		question->value.b=!question->value.b;
		question->changed=true;
		status=EFI_SUCCESS;
	}else if(character==' '&&question->opcode==EFI_IFR_ONE_OF_OP){
		status=cycle_one_of(question,true);
	}else if(character=='+'&&question->opcode==EFI_IFR_NUMERIC_OP){
		status=numeric_step(question,true);
	}else if(character=='-'&&question->opcode==EFI_IFR_NUMERIC_OP){
		status=numeric_step(question,false);
	}else if(character&&question->text){
		status=insert_text(question,character);
	}
	if(session_active(session))cursor_normalize(session);
done:
	mutex_unlock(&session->lock);
	return status;
}

static void merge_ifr(efi_hii_ifr*session,efi_hii_ifr*parsed){
	while(parsed->sets){
		container_val(set,list_first(parsed->sets),efi_hii_ifr_set,node);
		list_obj_strip(&parsed->sets,&set->node);
		list_obj_add(&session->sets,&set->node);
	}
	session->metadata+=parsed->metadata;
	session->opcodes+=parsed->opcodes;
	memzero(parsed,sizeof(*parsed));
}

static efi_status browser_run(efi_hii_database*hii,efi_hii_browser_session*session){
	efi_input_state*input=efi_provider_state(hii->domain,EFI_PROVIDER_INPUT);
	if(input)(void)efi_input_worker_start(input);
	while(session_active(session)){
		if(!efi_event_live(hii->domain))return EFI_ABORTED;
		efi_key_data key;
		if(pop_queued_key(session,&key))(void)apply_key(session,&key);
		else if(input&&efi_input_keyboard_pop(input,&key)==EFI_SUCCESS)(void)apply_key(session,&key);
		else task_msleep(1);
	}
	return EFI_SUCCESS;
}

static efi_status send_form(efi_form_browser_state*state,const uint64_t*args){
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
	mutex_init(&session->lock,"efi-form-browser");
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
		merge_ifr(&session->ifr,&parsed);
	}
	efi_provider_call_put(hii->domain,hii_instance);
	if(status==EFI_SUCCESS)status=select_form(session,args[3]?&formset:NULL,args[4]);
	if(status!=EFI_SUCCESS)goto done;
	if(args[6]){
		efi_browser_action_request request=EFI_BROWSER_ACTION_REQUEST_NONE;
		if(mm_copy_to_user(mm,args[6],&request,sizeof(request))){
			status=EFI_INVALID_PARAMETER;
			goto done;
		}
	}
	status=session_install(state,session);
	if(status!=EFI_SUCCESS)goto done;
	status=browser_run(hii,session);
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
	if(!width)return EFI_SUCCESS;
	if(!store->data)return EFI_NOT_READY;
	if(question->offset>store->size||width>store->size-question->offset)return EFI_DEVICE_ERROR;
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

static efi_status browser_commit(efi_hii_browser_session*session){
	efi_hii_ifr_eval eval=eval_init(session,NULL);
	for(list*f=list_first(session->set->forms);f;f=list_next(f)){
		container_val(form,f,efi_hii_ifr_form,node);
		eval.form=form;
		for(list*q=list_first(form->questions);q;q=list_next(q)){
			container_val(question,q,efi_hii_ifr_question,node);
			efi_hii_ifr_store*store=question->store?
				efi_hii_ifr_store_find(session->set,question->store):NULL;
			if(question->changed&&store&&store->kind!=EFI_HII_VARSTORE_EFI)
				return EFI_UNSUPPORTED;
			efi_hii_ifr_display_state state=efi_hii_ifr_question_state(&eval,question);
			if(state==EFI_HII_IFR_DISPLAY_SUPPRESS||state==EFI_HII_IFR_DISPLAY_DISABLE)continue;
			if(store&&store->kind==EFI_HII_VARSTORE_EFI){
				efi_status status=question_stage(question,store);
				if(status!=EFI_SUCCESS)return status;
			}
		}
	}
	for(list*l=list_first(session->set->stores);l;l=list_next(l)){
		container_val(store,l,efi_hii_ifr_store,node);
		if(store->kind!=EFI_HII_VARSTORE_EFI)continue;
		if(!store->data){
			efi_status status=store_prepare(session,store);
			if(status!=EFI_SUCCESS)return status;
		}
		efi_hii_config_buffer request={0};
		efi_status status=store_request(&request,store);
		if(status==EFI_SUCCESS)status=efi_hii_config_variable_write(
			session->hii,store,request.text,request.units,store->data,store->size
		);
		if(request.text)crypto_memzero(request.text,request.units*sizeof(char16));
		free(request.text);
		if(status!=EFI_SUCCESS)return status;
		store->loaded=true;
	}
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
	for(size_t i=0;i<text_count;i++)texts[i]->text[texts[i]->width/sizeof(char16)-1]=0;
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
				if(question->store!=store->id||!width||question->offset>store->size||
					width>store->size-question->offset)continue;
				status=append_question(&body,question,first);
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
		if(status==EFI_SUCCESS)status=callback_ranges(session,store,body,units,true);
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

efi_status efi_hii_browser_method(efi_form_browser_state*state,unsigned method,const uint64_t*args){
	if(method==EFI_FORM_BROWSER_SEND_FORM)return send_form(state,args);
	if(method==EFI_FORM_BROWSER_BROWSER_CALLBACK)return browser_callback(state,args);
	return EFI_UNSUPPORTED;
}

efi_status efi_hii_browser_key(efi_form_browser_state*state,const efi_key_data*key){
	if(!state||!key)return EFI_NOT_READY;
	efi_hii_browser_session*session=session_get_active(state);
	if(!session)return EFI_NOT_READY;
	efi_status status=queue_key(session,key);
	session_release(session);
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
