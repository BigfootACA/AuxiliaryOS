/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pointer-state.h"

bool efi_pointer_touchpad(const input_record*record){
	if(record->properties&(INPUT_PROP_DIRECT|INPUT_PROP_ACCELEROMETER))return false;
	return record->kind==INPUT_DEVICE_TOUCHPAD||
		(record->properties&(INPUT_PROP_POINTER|INPUT_PROP_BUTTONPAD|INPUT_PROP_TOPBUTTONPAD|INPUT_PROP_SEMI_MT));
}

static bool absolute_pointer_record(const input_record*record){
	if(record->properties&INPUT_PROP_ACCELEROMETER)return false;
	switch(record->kind){
		case INPUT_DEVICE_MOUSE:
		case INPUT_DEVICE_TOUCHPAD:
		case INPUT_DEVICE_TOUCHSCREEN:
		case INPUT_DEVICE_TABLET:return true;
		default:break;
	}
	if(record->properties&(INPUT_PROP_POINTER|INPUT_PROP_DIRECT|INPUT_PROP_POINTING_STICK)||efi_pointer_touchpad(record))return true;
	return efi_input_record_key(record,BTN_LEFT)||efi_input_record_key(record,BTN_RIGHT)||efi_input_record_key(record,BTN_TOUCH)||
		efi_input_record_key(record,BTN_TOOL_FINGER)||efi_input_record_key(record,BTN_TOOL_PEN)||efi_input_record_key(record,BTN_TOOL_RUBBER)||
		efi_input_record_key(record,BTN_STYLUS)||efi_input_record_key(record,EFI_POINTER_BTN_STYLUS2);
}

bool efi_pointer_axis_available(const efi_input_device*device,unsigned code){
	return code<=ABS_MAX&&efi_input_record_abs(&device->record,code)&&
		device->record.absinfo[code].maximum>device->record.absinfo[code].minimum;
}

unsigned efi_pointer_absolute_axis(const efi_input_device*device,efi_pointer_axis axis){
	if(axis==EFI_POINTER_X)return device->absolute_multitouch?ABS_MT_POSITION_X:ABS_X;
	if(axis==EFI_POINTER_Y)return device->absolute_multitouch?ABS_MT_POSITION_Y:ABS_Y;
	if(device->absolute_multitouch&&efi_pointer_axis_available(device,ABS_MT_PRESSURE))return ABS_MT_PRESSURE;
	if(efi_pointer_axis_available(device,ABS_PRESSURE))return ABS_PRESSURE;
	return EFI_POINTER_ABS_Z;
}

bool efi_pointer_pressure(const efi_input_device*device){
	unsigned code=efi_pointer_absolute_axis(device,EFI_POINTER_Z);
	return code==ABS_PRESSURE||code==ABS_MT_PRESSURE;
}

uint64_t efi_pointer_normalize(const efi_input_device*device,unsigned code,int32_t value){
	if(!efi_pointer_axis_available(device,code))return 0;
	const input_absinfo*info=&device->record.absinfo[code];
	int64_t clamped=MAX((int64_t)info->minimum,MIN((int64_t)info->maximum,(int64_t)value));
	return (uint64_t)(clamped-(int64_t)info->minimum);
}

int efi_pointer_relative_axis(const efi_input_device*device,unsigned code){
	if(!efi_input_record_rel(&device->record,code))return -1;
	switch(code){
		case REL_X:return EFI_POINTER_X;
		case REL_Y:return EFI_POINTER_Y;
		case EFI_POINTER_REL_Z:return EFI_POINTER_Z;
		case REL_WHEEL:
			if(!efi_input_record_rel(&device->record,EFI_POINTER_REL_Z))return EFI_POINTER_Z;
			break;
		case REL_WHEEL_HI_RES:
			if(!efi_input_record_rel(&device->record,EFI_POINTER_REL_Z)&&!efi_input_record_rel(&device->record,REL_WHEEL))return EFI_POINTER_Z;
			break;
		default:break;
	}
	return -1;
}

static bool pressed(const efi_input_device*device,const input_stream_state*sample,unsigned code){
	return efi_input_record_key(&device->record,code)&&(sample->keys[code/64U]&BIT(code%64U));
}

static bool primary_slot(const efi_input_device*device,const input_stream_state*sample,unsigned slot,int tracking){
	unsigned count=MIN(MIN(sample->mt_slot_count,device->record.mt_slot_count),INPUT_MT_MAX_SLOTS);
	if(slot>=count||sample->mt_tracking_id[slot]<0)return false;
	if(tracking>=0&&sample->mt_tracking_id[slot]!=tracking)return false;
	if(!efi_input_record_abs(&device->record,ABS_MT_TOOL_TYPE))return true;
	int tool=sample->mt_values[slot][ABS_MT_TOOL_TYPE-INPUT_MT_VALUE_MIN];
	return tool==MT_TOOL_FINGER||tool==MT_TOOL_PEN;
}

static void select_primary(efi_input_device*device,const input_stream_state*sample,efi_input_interface interface,efi_pointer_contact*contact){
	bool relative=interface==EFI_INPUT_INTERFACE_RELATIVE;
	unsigned preferred=relative?device->touchpad_primary_slot:device->primary_slot;
	bool valid=relative?device->touchpad_primary_valid:device->primary_valid;
	int tracking=relative?device->touchpad_tracking_id:device->primary_tracking_id;
	if(valid&&primary_slot(device,sample,preferred,tracking)){
		contact->primary_valid=true;
		contact->slot=preferred;
	}else{
		unsigned count=MIN(MIN(sample->mt_slot_count,device->record.mt_slot_count),INPUT_MT_MAX_SLOTS);
		for(unsigned slot=0;slot<count;slot++)if(primary_slot(device,sample,slot,-1)){
			contact->primary_valid=true;
			contact->slot=slot;
			break;
		}
	}
	contact->position_valid=contact->primary_valid;
	if(!contact->primary_valid&&valid){
		unsigned count=MIN(MIN(sample->mt_slot_count,device->record.mt_slot_count),INPUT_MT_MAX_SLOTS);
		if(preferred<count&&sample->mt_tracking_id[preferred]<0){
			bool supported_tool=true;
			if(efi_input_record_abs(&device->record,ABS_MT_TOOL_TYPE)){
				int tool=sample->mt_values[preferred][ABS_MT_TOOL_TYPE-INPUT_MT_VALUE_MIN];
				supported_tool=tool==MT_TOOL_FINGER||tool==MT_TOOL_PEN;
			}
			if(supported_tool){
				/* A release frame may carry the contact's final coordinates. */
				contact->slot=preferred;
				contact->position_valid=true;
			}
		}
	}
	contact->tracking_id=contact->primary_valid?sample->mt_tracking_id[contact->slot]:-1;
	if(relative){
		device->touchpad_primary_slot=contact->slot;
		device->touchpad_primary_valid=contact->primary_valid;
		device->touchpad_tracking_id=contact->tracking_id;
	}else{
		device->primary_slot=contact->slot;
		device->primary_valid=contact->primary_valid;
		device->primary_tracking_id=contact->tracking_id;
	}
}

void efi_pointer_contact_read(
	efi_input_device*device,const input_stream_state*sample,efi_input_interface interface,efi_pointer_contact*contact
){
	*contact=(efi_pointer_contact){.tracking_id=-1};
	if(device->absolute_multitouch)select_primary(device,sample,interface,contact);
	for(efi_pointer_axis axis=EFI_POINTER_X;axis<EFI_POINTER_AXIS_COUNT;axis++){
		unsigned code=efi_pointer_absolute_axis(device,axis);
		if(!efi_pointer_axis_available(device,code))continue;
		int32_t value=sample->absolute[code];
		if(code>=INPUT_MT_VALUE_MIN){
			if(contact->position_valid)value=sample->mt_values[contact->slot][code-INPUT_MT_VALUE_MIN];
			else value=device->record.absinfo[code].minimum;
		}
		const input_absinfo*info=&device->record.absinfo[code];
		contact->coordinate[axis]=MAX(info->minimum,MIN(info->maximum,value));
	}
	if(device->absolute_multitouch)contact->active=contact->primary_valid;
	else if(efi_input_record_key(&device->record,BTN_TOUCH))contact->active=pressed(device,sample,BTN_TOUCH);
	else if(efi_pointer_touchpad(&device->record)&&efi_input_record_key(&device->record,BTN_TOOL_FINGER))
		contact->active=pressed(device,sample,BTN_TOOL_FINGER);
	else if(efi_pointer_pressure(device)){
		unsigned pressure=efi_pointer_absolute_axis(device,EFI_POINTER_Z);
		contact->active=contact->coordinate[EFI_POINTER_Z]>device->record.absinfo[pressure].minimum;
	}else if(efi_input_record_key(&device->record,BTN_LEFT))contact->active=pressed(device,sample,BTN_LEFT);
	else contact->active=true;
	bool surface=efi_pointer_touchpad(&device->record);
	bool touch=efi_input_record_key(&device->record,BTN_TOUCH)||efi_input_record_key(&device->record,BTN_TOOL_FINGER)||
		device->absolute_multitouch||efi_pointer_pressure(device);
	contact->left=pressed(device,sample,BTN_LEFT)||(surface&&touch&&contact->active);
	contact->right=pressed(device,sample,BTN_RIGHT);
	contact->alternate=pressed(device,sample,BTN_RIGHT)||pressed(device,sample,BTN_STYLUS)||pressed(device,sample,EFI_POINTER_BTN_STYLUS2);
}

efi_absolute_pointer_state efi_pointer_absolute_state(efi_input_device*device,const efi_pointer_contact*contact){
	efi_absolute_pointer_state state;
	memset(&state,0,sizeof(state));
	state.cur_x=efi_pointer_normalize(device,efi_pointer_absolute_axis(device,EFI_POINTER_X),contact->coordinate[EFI_POINTER_X]);
	state.cur_y=efi_pointer_normalize(device,efi_pointer_absolute_axis(device,EFI_POINTER_Y),contact->coordinate[EFI_POINTER_Y]);
	if(device->absolute_multitouch&&!contact->position_valid){
		state.cur_x=device->absolute_previous.cur_x;
		state.cur_y=device->absolute_previous.cur_y;
	}
	state.cur_z=efi_pointer_normalize(device,efi_pointer_absolute_axis(device,EFI_POINTER_Z),contact->coordinate[EFI_POINTER_Z]);
	if(efi_pointer_pressure(device)&&!contact->active)state.cur_z=0;
	bool contact_cap=efi_input_record_key(&device->record,BTN_TOUCH)||efi_input_record_key(&device->record,BTN_LEFT)||
		(efi_pointer_touchpad(&device->record)&&efi_input_record_key(&device->record,BTN_TOOL_FINGER))||
		device->absolute_multitouch||efi_pointer_pressure(device);
	/* Tablets may advertise BTN_TOUCH but report clicks through BTN_LEFT. */
	if((contact_cap&&contact->active)||contact->left)state.active_buttons|=EFI_ABSP_TouchActive;
	if((device->absolute_mode.attrs&EFI_ABSP_SupportsAltActive)&&contact->alternate)state.active_buttons|=EFI_ABS_AltActive;
	return state;
}

void efi_pointer_relative_rebase(efi_input_device*device,const input_stream_state*sample){
	efi_pointer_contact contact;
	device->touchpad_primary_valid=false;
	device->touchpad_tracking_id=-1;
	efi_pointer_contact_read(device,sample,EFI_INPUT_INTERFACE_RELATIVE,&contact);
	device->previous_left=device->relative_mode.left_btn&&contact.left;
	device->previous_right=device->relative_mode.right_btn&&contact.right;
	device->touchpad_contact=contact.active;
	device->touchpad_previous[EFI_POINTER_X]=contact.coordinate[EFI_POINTER_X];
	device->touchpad_previous[EFI_POINTER_Y]=contact.coordinate[EFI_POINTER_Y];
	memset(device->relative_pending,0,sizeof(device->relative_pending));
	device->relative_head=0;
	__atomic_store_n(&device->relative_count,0,__ATOMIC_RELEASE);
}

void efi_pointer_absolute_rebase(efi_input_device*device,const input_stream_state*sample){
	efi_pointer_contact contact;
	device->primary_valid=false;
	device->primary_tracking_id=-1;
	efi_pointer_contact_read(device,sample,EFI_INPUT_INTERFACE_ABSOLUTE,&contact);
	device->absolute_previous=efi_pointer_absolute_state(device,&contact);
	device->absolute_head=0;
	__atomic_store_n(&device->absolute_count,0,__ATOMIC_RELEASE);
}

void efi_input_pointer_initialize(efi_input_device*device){
	const input_record*record=&device->record;
	bool mt=record->mt_slot_count&&efi_input_record_abs(record,ABS_MT_TRACKING_ID)&&
		(efi_pointer_axis_available(device,ABS_MT_POSITION_X)||efi_pointer_axis_available(device,ABS_MT_POSITION_Y));
	device->absolute_multitouch=mt;
	bool pad=efi_pointer_touchpad(record);
	bool raw_x=efi_input_record_rel(record,REL_X),raw_y=efi_input_record_rel(record,REL_Y);
	unsigned abs_x=efi_pointer_absolute_axis(device,EFI_POINTER_X),abs_y=efi_pointer_absolute_axis(device,EFI_POINTER_Y);
	bool derive_x=pad&&!raw_x&&efi_pointer_axis_available(device,abs_x);
	bool derive_y=pad&&!raw_y&&efi_pointer_axis_available(device,abs_y);
	device->touchpad_relative=derive_x||derive_y;
	device->relative_mode=(efi_simple_pointer_mode){0};
	device->absolute_mode=(efi_absolute_pointer_mode){0};
	/* EDK II UsbMouseDxe uses nominal 8 counts/mm, not measured device DPI. */
	if(raw_x)device->relative_mode.res_x=EFI_POINTER_NOMINAL_MOUSE;
	else if(derive_x)device->relative_mode.res_x=record->absinfo[abs_x].resolution>0?record->absinfo[abs_x].resolution:EFI_POINTER_NOMINAL_MOUSE;
	if(raw_y)device->relative_mode.res_y=EFI_POINTER_NOMINAL_MOUSE;
	else if(derive_y)device->relative_mode.res_y=record->absinfo[abs_y].resolution>0?record->absinfo[abs_y].resolution:EFI_POINTER_NOMINAL_MOUSE;
	if(efi_input_record_rel(record,EFI_POINTER_REL_Z))device->relative_mode.res_z=EFI_POINTER_NOMINAL_MOUSE;
	else if(efi_input_record_rel(record,REL_WHEEL))device->relative_mode.res_z=EFI_POINTER_NOMINAL_WHEEL;
	else if(efi_input_record_rel(record,REL_WHEEL_HI_RES))device->relative_mode.res_z=EFI_POINTER_HIGH_RES_WHEEL;
	bool pad_contact=efi_input_record_key(record,BTN_TOUCH)||efi_input_record_key(record,BTN_TOOL_FINGER)||mt||efi_pointer_pressure(device);
	device->relative_mode.left_btn=efi_input_record_key(record,BTN_LEFT)||(pad&&pad_contact);
	device->relative_mode.right_btn=efi_input_record_key(record,BTN_RIGHT);
	device->relative=device->relative_mode.res_x||device->relative_mode.res_y||device->relative_mode.res_z||
		device->relative_mode.left_btn||device->relative_mode.right_btn;
	if(record->properties&INPUT_PROP_ACCELEROMETER)device->relative=false;
	unsigned z=efi_pointer_absolute_axis(device,EFI_POINTER_Z);
	device->absolute_mode.abs_max_x=efi_pointer_normalize(device,abs_x,record->absinfo[abs_x].maximum);
	device->absolute_mode.abs_max_y=efi_pointer_normalize(device,abs_y,record->absinfo[abs_y].maximum);
	device->absolute_mode.abs_max_z=efi_pointer_normalize(device,z,record->absinfo[z].maximum);
	if(efi_pointer_pressure(device))device->absolute_mode.attrs|=EFI_ABSP_SupportsPressureAsZ;
	if(efi_input_record_key(record,BTN_RIGHT)||efi_input_record_key(record,BTN_STYLUS)||efi_input_record_key(record,EFI_POINTER_BTN_STYLUS2))
		device->absolute_mode.attrs|=EFI_ABSP_SupportsAltActive;
	device->absolute=absolute_pointer_record(record)&&
		(device->absolute_mode.abs_max_x||device->absolute_mode.abs_max_y||device->absolute_mode.abs_max_z);
	efi_pointer_relative_rebase(device,&device->sample);
	efi_pointer_absolute_rebase(device,&device->sample);
}
