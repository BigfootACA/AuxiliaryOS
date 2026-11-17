/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"form-browser-private.h"
#include"string-private.h"
#include"../console/console-private.h"
#include"../input/input-private.h"
#include"../call-private.h"
#include<kernel/core/log.h>
#include<kernel/task/task.h>

typedef struct popup_option{
	efi_hii_popup_selection selection;
	const char16*label;
}popup_option;

static efi_status popup_acquire_locked(efi_form_browser_state*state,uint64_t*sequence){
	if(state->popup_active){
		return EFI_OUT_OF_RESOURCES;
	}
	efi_hii_browser_session*session=state->session;
	bool blocked=false;
	if(session){
		mutex_lock_uninterruptible(&session->lock);
		blocked=__atomic_load_n(&session->active,__ATOMIC_ACQUIRE)&&
			(session->owner!=task_current()||!session->callback_question);
		mutex_unlock(&session->lock);
	}
	if(blocked){
		return EFI_OUT_OF_RESOURCES;
	}
	state->popup_active=true;
	*sequence=++state->popup_sequence;
	return EFI_SUCCESS;
}

static efi_status popup_acquire_at(
	efi_form_browser_state*state,uint64_t epoch,uint64_t*sequence
){
	if(!state||!sequence)return EFI_INVALID_PARAMETER;
	if(!efi_hii_runtime_available(state->domain))return EFI_NOT_READY;
	mutex_lock_uninterruptible(&state->lock);
	efi_status status=EFI_SUCCESS;
	bool aborted=false;
#ifdef CONFIG_SELFTEST
	aborted=state->test_abort;
#endif
	if(aborted||state->popup_epoch!=epoch)status=EFI_ABORTED;
	else status=popup_acquire_locked(state,sequence);
	mutex_unlock(&state->lock);
	return status;
}

efi_status efi_hii_popup_acquire(efi_form_browser_state*state,uint64_t*sequence){
	if(!state||!sequence)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&state->lock);
	uint64_t epoch=state->popup_epoch;
	mutex_unlock(&state->lock);
	return popup_acquire_at(state,epoch,sequence);
}

uint64_t efi_hii_popup_epoch(efi_form_browser_state*state){
	if(!state)return 0;
	mutex_lock_uninterruptible(&state->lock);
	uint64_t epoch=state->popup_epoch;
	mutex_unlock(&state->lock);
	return epoch;
}

void efi_hii_popup_release(efi_form_browser_state*state,uint64_t sequence){
	if(!state)return;
	mutex_lock_uninterruptible(&state->lock);
	if(state->popup_active&&state->popup_sequence==sequence)state->popup_active=false;
	mutex_unlock(&state->lock);
	efi_input_state*input=efi_provider_state(state->domain,EFI_PROVIDER_INPUT);
	if(input)efi_input_wake_waiters(input);
}

static efi_status popup_text(efi_console_state*console,const char16*text){
	if(!console||!console->standard_output||!text)return EFI_DEVICE_ERROR;
	return efi_console_text_write(console->standard_output,text);
}

static efi_status popup_newline(efi_console_state*console){
	return popup_text(console,L"\r\n");
}

static size_t popup_options(efi_hii_popup_type type,popup_option options[3]){
	switch(type){
		case EFI_HII_POPUP_TYPE_OK:
			options[0]=(popup_option){EFI_HII_POPUP_SELECTION_OK,L"OK"};
			return 1;
		case EFI_HII_POPUP_TYPE_OK_CANCEL:
			options[0]=(popup_option){EFI_HII_POPUP_SELECTION_OK,L"OK"};
			options[1]=(popup_option){EFI_HII_POPUP_SELECTION_CANCEL,L"Cancel"};
			return 2;
		case EFI_HII_POPUP_TYPE_YES_NO:
			options[0]=(popup_option){EFI_HII_POPUP_SELECTION_YES,L"Yes"};
			options[1]=(popup_option){EFI_HII_POPUP_SELECTION_NO,L"No"};
			return 2;
		case EFI_HII_POPUP_TYPE_YES_NO_CANCEL:
			options[0]=(popup_option){EFI_HII_POPUP_SELECTION_YES,L"Yes"};
			options[1]=(popup_option){EFI_HII_POPUP_SELECTION_NO,L"No"};
			options[2]=(popup_option){EFI_HII_POPUP_SELECTION_CANCEL,L"Cancel"};
			return 3;
		default:return 0;
	}
}

static bool popup_has(const popup_option*options,size_t count,efi_hii_popup_selection selection){
	for(size_t i=0;i<count;i++)if(options[i].selection==selection)return true;
	return false;
}

static efi_status popup_options_draw(
	efi_console_state*console,const popup_option*options,size_t count,size_t cursor
){
	for(size_t i=0;i<count;i++){
		efi_status status;
		if(i){
			status=popup_text(console,L"  ");
			if(status!=EFI_SUCCESS)return status;
		}
		status=popup_text(console,i==cursor?L"["L"\u25ba":L" ");
		if(status!=EFI_SUCCESS)return status;
		status=popup_text(console,options[i].label);
		if(status!=EFI_SUCCESS)return status;
		status=popup_text(console,i==cursor?L"]":L" ");
		if(status!=EFI_SUCCESS)return status;
	}
	return EFI_SUCCESS;
}

static efi_status popup_options_redraw(
	efi_console_state*console,const popup_option*options,size_t count,size_t cursor
){
	efi_status status=popup_text(console,L"\r");
	if(status!=EFI_SUCCESS)return status;
	if(!console||!console->standard_output)return EFI_DEVICE_ERROR;
	status=efi_console_erase_line(console->standard_output);
	if(status!=EFI_SUCCESS)return status;
	return popup_options_draw(console,options,count,cursor);
}

static efi_status popup_draw(
	efi_console_state*console,efi_hii_popup_style style,const char16*message,
	const popup_option*options,size_t count,size_t cursor
){
	efi_status status=popup_newline(console);
	if(status!=EFI_SUCCESS)return status;
	if(style==EFI_HII_POPUP_STYLE_WARNING)status=popup_text(console,L"Warning: ");
	else if(style==EFI_HII_POPUP_STYLE_ERROR)status=popup_text(console,L"Error: ");
	else status=popup_text(console,L"Information: ");
	if(status!=EFI_SUCCESS)return status;
	status=popup_text(console,message);
	if(status!=EFI_SUCCESS)return status;
	status=popup_newline(console);
	if(status!=EFI_SUCCESS)return status;
	return popup_options_draw(console,options,count,cursor);
}

static efi_status popup_wait(
	efi_form_browser_state*state,uint64_t sequence,efi_input_state*input,
	const popup_option*options,size_t count,efi_hii_popup_selection*selection
){
	efi_console_state*console=efi_provider_state(state->domain,EFI_PROVIDER_CONSOLE);
	size_t cursor=0;
	bool warned=false;
	*selection=options[0].selection;
	while(true){
		mutex_lock_uninterruptible(&state->lock);
		bool active=state->popup_active&&state->popup_sequence==sequence;
		mutex_unlock(&state->lock);
		if(!active)return EFI_ABORTED;
		if(!efi_event_live(state->domain))return EFI_ABORTED;
		if(!input)return EFI_DEVICE_ERROR;
		efi_key_data key;
		efi_status status=efi_input_keyboard_pop(input,&key);
		if(status==EFI_NOT_READY){
			uint64_t generation=__atomic_load_n(&input->key_generation,__ATOMIC_ACQUIRE);
			wait_queue_entry entry;
			wait_queue*queues[]={&input->worker_wait};
			int r=wait_queue_prepare_many(&entry,queues,1,0,false);
			if(r)return r==EINTR?EFI_ABORTED:EFI_DEVICE_ERROR;
			mutex_lock_uninterruptible(&state->lock);
			active=state->popup_active&&state->popup_sequence==sequence;
			mutex_unlock(&state->lock);
			if(!active){
				wait_queue_cancel_prepared();
				return EFI_ABORTED;
			}
			if(!efi_event_live(state->domain)){
				wait_queue_cancel_prepared();
				return EFI_ABORTED;
			}
			if(__atomic_load_n(&input->key_generation,__ATOMIC_ACQUIRE)!=generation){
				wait_queue_cancel_prepared();
				continue;
			}
			status=efi_input_keyboard_pop(input,&key);
			if(status==EFI_NOT_READY){
				r=wait_queue_sleep_prepared();
				if(r==EINTR)return EFI_ABORTED;
				if(r)return EFI_DEVICE_ERROR;
				continue;
			}
			wait_queue_cancel_prepared();
		}
		if(status==EFI_DEVICE_ERROR){
			if(!warned){
				log_warn("EFI HII popup: keyboard queue overflow; waiting for input");
				warned=true;
			}
			continue;
		}
		if(status!=EFI_SUCCESS)return status;
		char16 character=key.key.unicode_char;
		uint16_t scan=key.key.scan_code;
		if(character==CHAR_CARRIAGE_RETURN){
			*selection=options[cursor].selection;
			return EFI_SUCCESS;
		}
		if((character=='y'||character=='Y')&&popup_has(options,count,EFI_HII_POPUP_SELECTION_YES)){
			*selection=EFI_HII_POPUP_SELECTION_YES;
			return EFI_SUCCESS;
		}
		if((character=='n'||character=='N')&&popup_has(options,count,EFI_HII_POPUP_SELECTION_NO)){
			*selection=EFI_HII_POPUP_SELECTION_NO;
			return EFI_SUCCESS;
		}
		if((character=='o'||character=='O')&&popup_has(options,count,EFI_HII_POPUP_SELECTION_OK)){
			*selection=EFI_HII_POPUP_SELECTION_OK;
			return EFI_SUCCESS;
		}
		if((character=='c'||character=='C')&&popup_has(options,count,EFI_HII_POPUP_SELECTION_CANCEL)){
			*selection=EFI_HII_POPUP_SELECTION_CANCEL;
			return EFI_SUCCESS;
		}
		if(scan==SCAN_ESC&&popup_has(options,count,EFI_HII_POPUP_SELECTION_CANCEL)){
			*selection=EFI_HII_POPUP_SELECTION_CANCEL;
			return EFI_SUCCESS;
		}
		if(scan==SCAN_RIGHT||scan==SCAN_DOWN)cursor=(cursor+1)%count;
		else if(scan==SCAN_LEFT||scan==SCAN_UP)cursor=(cursor+count-1)%count;
		else continue;
		status=popup_options_redraw(console,options,count,cursor);
		if(status!=EFI_SUCCESS){
			log_warn("EFI HII popup: failed to redraw popup options: 0x%llx",(unsigned long long)status);
			return EFI_DEVICE_ERROR;
		}
	}
}

efi_status efi_hii_popup_method_epoch(
	efi_provider_call*call,efi_form_browser_state*state,const uint64_t*args,uint64_t epoch
){
	if(!state||!args)return EFI_INVALID_PARAMETER;
	if(!efi_hii_runtime_available(state->domain))return EFI_NOT_READY;
	uint32_t style=(uint32_t)args[1],type=(uint32_t)args[2];
	efi_string_id message=(efi_string_id)args[4];
	if(args[0]!=state->popup_interface||type>EFI_HII_POPUP_TYPE_YES_NO_CANCEL||!args[3]||!message)
		return EFI_INVALID_PARAMETER;
	if(args[5]&&!efi_hii_output(state->hii,args[5],sizeof(efi_hii_popup_selection)))
		return EFI_INVALID_PARAMETER;
	if(efi_provider_call_tpl(call)>TPL_CALLBACK)return EFI_UNSUPPORTED;
	char16*text=malloc(EFI_HII_STRING_UNIT_LIMIT*sizeof(*text));
	if(!text)return EFI_OUT_OF_RESOURCES;
#ifdef CONFIG_SELFTEST
	complete(&state->popup_string_read);
#endif
	efi_provider_instance*instance=efi_provider_call_get(
		state->domain,EFI_PROVIDER_HII_DATABASE,EFI_PROVIDER_CALL_CONTEXT
	);
	if(!instance){
		free(text);
		return EFI_NOT_READY;
	}
	efi_status status=efi_hii_browser_string_read(
		state->hii,args[3],message,text,EFI_HII_STRING_UNIT_LIMIT
	);
	efi_provider_call_put(state->domain,instance);
	if(status!=EFI_SUCCESS){
		free(text);
		if(status==EFI_OUT_OF_RESOURCES||status==EFI_BUFFER_TOO_SMALL)return EFI_OUT_OF_RESOURCES;
		return EFI_INVALID_PARAMETER;
	}
	uint64_t sequence=0;
	status=popup_acquire_at(state,epoch,&sequence);
	if(status!=EFI_SUCCESS){
		free(text);
		return status;
	}
	efi_input_state*input=efi_provider_state(state->domain,EFI_PROVIDER_INPUT);
	if(args[5]&&input){
		efi_input_keyboard_flush(input);
#ifdef CONFIG_SELFTEST
		complete(&state->popup_flush);
#endif
	}
	popup_option options[3]={0};
	size_t count=popup_options((efi_hii_popup_type)type,options);
	efi_hii_popup_selection selection=options[0].selection;
	efi_console_state*console=efi_provider_state(state->domain,EFI_PROVIDER_CONSOLE);
	efi_simple_text_output_mode saved={0};
	bool output_ready=console&&console->standard_output;
	if(output_ready)efi_console_mode_save(console->standard_output,&saved);
	bool drawn=false;
	status=popup_draw(console,(efi_hii_popup_style)style,text,options,count,0);
	if(status!=EFI_SUCCESS){
		log_warn("EFI HII popup: failed to draw popup: 0x%llx",(unsigned long long)status);
		status=EFI_DEVICE_ERROR;
		goto cleanup;
	}
	drawn=true;
	if(args[5]){
		status=input?efi_input_worker_ensure(input):EFI_DEVICE_ERROR;
		if(status==EFI_SUCCESS)status=popup_wait(state,sequence,input,options,count,&selection);
	}else status=EFI_SUCCESS;
cleanup:
	if(output_ready){
		if(drawn){
			efi_status line=popup_newline(console);
			if(line!=EFI_SUCCESS){
				log_warn("EFI HII popup: failed to finish popup output: 0x%llx",(unsigned long long)line);
				if(status==EFI_SUCCESS)status=EFI_DEVICE_ERROR;
			}
		}
		efi_status restore=efi_console_mode_restore(console->standard_output,&saved);
		if(restore!=EFI_SUCCESS){
			log_warn("EFI HII popup: failed to restore console mode: 0x%llx",(unsigned long long)restore);
			if(status==EFI_SUCCESS)status=EFI_DEVICE_ERROR;
		}
	}
	efi_hii_popup_release(state,sequence);
	free(text);
	if(status==EFI_SUCCESS&&args[5]&&mm_copy_to_user(
		state->domain->mm,args[5],&selection,sizeof(selection)
	))return EFI_INVALID_PARAMETER;
	return status;
}

efi_status efi_hii_popup_method(
	efi_provider_call*call,efi_form_browser_state*state,const uint64_t*args
){
	if(!state||!args)return EFI_INVALID_PARAMETER;
	uint64_t epoch=efi_hii_popup_epoch(state);
	return efi_hii_popup_method_epoch(call,state,args,epoch);
}
