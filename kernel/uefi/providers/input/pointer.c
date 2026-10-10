/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pointer-state.h"

static void add_delta(efi_input_device*device,unsigned axis,int64_t value){
	int64_t current=device->relative_pending[axis];
	if((value>0&&current>INT64_MAX-value)||(value<0&&current<INT64_MIN-value)){
		device->relative_pending[axis]=value>0?INT64_MAX:INT64_MIN;
		__atomic_store_n(&device->relative_error,true,__ATOMIC_RELEASE);
	}else device->relative_pending[axis]=current+value;
}

static void seed_relative(efi_input_device*device,const efi_pointer_contact*contact){
	device->relative_frames[0]=(efi_input_relative_frame){
		.left=device->relative_mode.left_btn&&contact->left,
		.right=device->relative_mode.right_btn&&contact->right,
	};
	device->relative_head=0;
	__atomic_store_n(&device->relative_count,1,__ATOMIC_RELEASE);
	device->previous_left=device->relative_frames[0].left;
	device->previous_right=device->relative_frames[0].right;
	memset(device->relative_pending,0,sizeof(device->relative_pending));
}

static void relative_report(efi_input_device*device){
	unsigned slot=device->touchpad_primary_slot;
	int tracking=device->touchpad_tracking_id;
	efi_pointer_contact contact;
	efi_pointer_contact_read(device,&device->sample,EFI_INPUT_INTERFACE_RELATIVE,&contact);
	if(device->touchpad_relative){
		bool tracks_contact=efi_input_record_key(&device->record,BTN_TOUCH)||efi_input_record_key(&device->record,BTN_TOOL_FINGER)||
			device->absolute_multitouch||efi_pointer_pressure(device);
		bool same=!tracks_contact||(device->touchpad_contact&&contact.active);
		if(device->absolute_multitouch)same&=contact.primary_valid&&contact.slot==slot&&contact.tracking_id==tracking;
		if(same)for(efi_pointer_axis axis=EFI_POINTER_X;axis<=EFI_POINTER_Y;axis++){
			unsigned raw=axis==EFI_POINTER_X?REL_X:REL_Y;
			unsigned absolute=efi_pointer_absolute_axis(device,axis);
			if(!efi_input_record_rel(&device->record,raw)&&efi_pointer_axis_available(device,absolute)){
				int64_t delta=(int64_t)contact.coordinate[axis]-(int64_t)device->touchpad_previous[axis];
				add_delta(device,axis,delta);
			}
		}
		device->touchpad_previous[EFI_POINTER_X]=contact.coordinate[EFI_POINTER_X];
		device->touchpad_previous[EFI_POINTER_Y]=contact.coordinate[EFI_POINTER_Y];
		device->touchpad_contact=contact.active;
	}
	bool left=device->relative_mode.left_btn&&contact.left,right=device->relative_mode.right_btn&&contact.right;
	bool changed=left!=device->previous_left||right!=device->previous_right;
	for(efi_pointer_axis axis=EFI_POINTER_X;axis<EFI_POINTER_AXIS_COUNT;axis++)changed|=device->relative_pending[axis]!=0;
	if(!changed){
		if(device->relative_error)efi_input_signal(device,EFI_INPUT_INTERFACE_RELATIVE);
		return;
	}
	if(device->relative_count==EFI_INPUT_POINTER_CAPACITY){
		/* Lost movement must never leave a discarded button release permanently stuck. */
		__atomic_store_n(&device->relative_error,true,__ATOMIC_RELEASE);
		seed_relative(device,&contact);
	}else{
		unsigned index=(device->relative_head+device->relative_count)%EFI_INPUT_POINTER_CAPACITY;
		efi_input_relative_frame*frame=&device->relative_frames[index];
		memcpy(frame->delta,device->relative_pending,sizeof(frame->delta));
		frame->left=left;
		frame->right=right;
		device->previous_left=left;
		device->previous_right=right;
		memset(device->relative_pending,0,sizeof(device->relative_pending));
		__atomic_store_n(&device->relative_count,device->relative_count+1,__ATOMIC_RELEASE);
	}
	efi_input_signal(device,EFI_INPUT_INTERFACE_RELATIVE);
}

static bool absolute_changed(const efi_absolute_pointer_state*a,const efi_absolute_pointer_state*b){
	return a->cur_x!=b->cur_x||a->cur_y!=b->cur_y||a->cur_z!=b->cur_z||a->active_buttons!=b->active_buttons;
}

static void absolute_report(efi_input_device*device){
	efi_pointer_contact contact;
	efi_pointer_contact_read(device,&device->sample,EFI_INPUT_INTERFACE_ABSOLUTE,&contact);
	efi_absolute_pointer_state current=efi_pointer_absolute_state(device,&contact);
	if(!absolute_changed(&current,&device->absolute_previous))return;
	if(device->absolute_count==EFI_INPUT_POINTER_CAPACITY){
		__atomic_store_n(&device->absolute_error,true,__ATOMIC_RELEASE);
		device->absolute_head=0;
		device->absolute_frames[0]=current;
		__atomic_store_n(&device->absolute_count,1,__ATOMIC_RELEASE);
	}else{
		unsigned index=(device->absolute_head+device->absolute_count)%EFI_INPUT_POINTER_CAPACITY;
		device->absolute_frames[index]=current;
		__atomic_store_n(&device->absolute_count,device->absolute_count+1,__ATOMIC_RELEASE);
	}
	device->absolute_previous=current;
	efi_input_signal(device,EFI_INPUT_INTERFACE_ABSOLUTE);
}

void efi_input_pointer_event(efi_input_device*device,const input_event_data*event){
	if(!device||!event)return;
	if(device->relative&&event->sequence>=device->reset_sequence[EFI_INPUT_INTERFACE_RELATIVE]&&event->type==EV_REL){
		int axis=efi_pointer_relative_axis(device,event->code);
		if(axis>=0)add_delta(device,(unsigned)axis,event->value);
	}
	if(event->type!=EV_SYN||event->code!=SYN_REPORT)return;
	if(device->relative&&event->sequence>=device->reset_sequence[EFI_INPUT_INTERFACE_RELATIVE])relative_report(device);
	if(device->absolute&&event->sequence>=device->reset_sequence[EFI_INPUT_INTERFACE_ABSOLUTE])absolute_report(device);
}

void efi_input_pointer_reset(efi_input_device*device,efi_input_interface interface,const input_stream_state*sample){
	if(!device||!sample)return;
	if(interface==EFI_INPUT_INTERFACE_RELATIVE){
		efi_pointer_relative_rebase(device,sample);
		__atomic_store_n(&device->relative_error,false,__ATOMIC_RELEASE);
		efi_input_signal(device,interface);
	}else if(interface==EFI_INPUT_INTERFACE_ABSOLUTE){
		efi_pointer_absolute_rebase(device,sample);
		__atomic_store_n(&device->absolute_error,false,__ATOMIC_RELEASE);
		efi_input_signal(device,interface);
	}
}

void efi_input_pointer_resync(efi_input_device*device){
	if(!device)return;
	efi_pointer_relative_rebase(device,&device->sample);
	efi_pointer_absolute_rebase(device,&device->sample);
	if(device->relative){
		efi_pointer_contact contact;
		efi_pointer_contact_read(device,&device->sample,EFI_INPUT_INTERFACE_RELATIVE,&contact);
		seed_relative(device,&contact);
		efi_input_signal(device,EFI_INPUT_INTERFACE_RELATIVE);
	}
	if(device->absolute){
		device->absolute_frames[0]=device->absolute_previous;
		__atomic_store_n(&device->absolute_count,1,__ATOMIC_RELEASE);
		efi_input_signal(device,EFI_INPUT_INTERFACE_ABSOLUTE);
	}
}

static int32_t delta_chunk(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static efi_status relative_get(efi_input_device*device,uintn_t output){
	efi_domain*domain=device->state->domain;
	if(!efi_provider_user_range(domain->mm,output,sizeof(efi_simple_pointer_state),VM_WRITE))return EFI_INVALID_PARAMETER;
	if(!device->present||device->sample.disconnected)return EFI_DEVICE_ERROR;
	if(device->relative_error){
		__atomic_store_n(&device->relative_error,false,__ATOMIC_RELEASE);
		efi_input_signal(device,EFI_INPUT_INTERFACE_RELATIVE);
		return EFI_DEVICE_ERROR;
	}
	if(!device->relative_count)return EFI_NOT_READY;
	efi_input_relative_frame*frame=&device->relative_frames[device->relative_head];
	efi_simple_pointer_state state;
	memset(&state,0,sizeof(state));
	state.rel_move_x=delta_chunk(frame->delta[EFI_POINTER_X]);
	state.rel_move_y=delta_chunk(frame->delta[EFI_POINTER_Y]);
	state.rel_move_z=delta_chunk(frame->delta[EFI_POINTER_Z]);
	state.left_btn=frame->left;
	state.right_btn=frame->right;
	if(mm_copy_to_user(domain->mm,output,&state,sizeof(state)))return EFI_INVALID_PARAMETER;
	frame->delta[EFI_POINTER_X]-=state.rel_move_x;
	frame->delta[EFI_POINTER_Y]-=state.rel_move_y;
	frame->delta[EFI_POINTER_Z]-=state.rel_move_z;
	if(!frame->delta[EFI_POINTER_X]&&!frame->delta[EFI_POINTER_Y]&&!frame->delta[EFI_POINTER_Z]){
		device->relative_head=(device->relative_head+1)%EFI_INPUT_POINTER_CAPACITY;
		__atomic_store_n(&device->relative_count,device->relative_count-1,__ATOMIC_RELEASE);
	}
	efi_input_signal(device,EFI_INPUT_INTERFACE_RELATIVE);
	return EFI_SUCCESS;
}

static efi_status absolute_get(efi_input_device*device,uintn_t output){
	efi_domain*domain=device->state->domain;
	if(!efi_provider_user_range(domain->mm,output,sizeof(efi_absolute_pointer_state),VM_WRITE))return EFI_INVALID_PARAMETER;
	if(!device->present||device->sample.disconnected)return EFI_DEVICE_ERROR;
	if(device->absolute_error){
		__atomic_store_n(&device->absolute_error,false,__ATOMIC_RELEASE);
		efi_input_signal(device,EFI_INPUT_INTERFACE_ABSOLUTE);
		return EFI_DEVICE_ERROR;
	}
	if(!device->absolute_count)return EFI_NOT_READY;
	efi_absolute_pointer_state*frame=&device->absolute_frames[device->absolute_head];
	efi_absolute_pointer_state state;
	memset(&state,0,sizeof(state));
	state.cur_x=frame->cur_x;
	state.cur_y=frame->cur_y;
	state.cur_z=frame->cur_z;
	state.active_buttons=frame->active_buttons;
	if(mm_copy_to_user(domain->mm,output,&state,sizeof(state)))return EFI_INVALID_PARAMETER;
	device->absolute_head=(device->absolute_head+1)%EFI_INPUT_POINTER_CAPACITY;
	__atomic_store_n(&device->absolute_count,device->absolute_count-1,__ATOMIC_RELEASE);
	efi_input_signal(device,EFI_INPUT_INTERFACE_ABSOLUTE);
	return EFI_SUCCESS;
}

efi_status efi_input_pointer(efi_input_device*device,efi_input_method method,const uint64_t*args){
	if(!device||!args)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_INPUT_RELATIVE_RESET:
			if(!device->relative)return EFI_UNSUPPORTED;
			return efi_input_reset_interface(device,EFI_INPUT_INTERFACE_RELATIVE);
		case EFI_INPUT_ABSOLUTE_RESET:
			if(!device->absolute)return EFI_UNSUPPORTED;
			return efi_input_reset_interface(device,EFI_INPUT_INTERFACE_ABSOLUTE);
		case EFI_INPUT_RELATIVE_GET_STATE:
			if(!device->relative)return EFI_UNSUPPORTED;
			return relative_get(device,args[1]);
		case EFI_INPUT_ABSOLUTE_GET_STATE:
			if(!device->absolute)return EFI_UNSUPPORTED;
			return absolute_get(device,args[1]);
		default:return EFI_UNSUPPORTED;
	}
}
