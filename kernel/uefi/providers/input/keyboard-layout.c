/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"input-private.h"
#include"keyboard-map.h"
#include<efi/efi_hii.h>

static efi_key key_position(unsigned code){
	/* Store position plus one so that an unmapped code is distinguishable from Left Ctrl. */
	static const uint8_t positions[]={
		[KEY_1]=efi_key_e1+1,[KBD_KEY_2]=efi_key_e2+1,[KBD_KEY_3]=efi_key_e3+1,[KBD_KEY_4]=efi_key_e4+1,
		[KBD_KEY_5]=efi_key_e5+1,[KBD_KEY_6]=efi_key_e6+1,[KBD_KEY_7]=efi_key_e7+1,[KBD_KEY_8]=efi_key_e8+1,
		[KBD_KEY_9]=efi_key_e9+1,[KBD_KEY_0]=efi_key_e10+1,[KBD_KEY_MINUS]=efi_key_e11+1,[KBD_KEY_EQUAL]=efi_key_e12+1,
		[KBD_KEY_Q]=efi_key_d1+1,[KBD_KEY_W]=efi_key_d2+1,[KBD_KEY_E]=efi_key_d3+1,[KBD_KEY_R]=efi_key_d4+1,
		[KBD_KEY_T]=efi_key_d5+1,[KBD_KEY_Y]=efi_key_d6+1,[KBD_KEY_U]=efi_key_d7+1,[KBD_KEY_I]=efi_key_d8+1,
		[KBD_KEY_O]=efi_key_d9+1,[KBD_KEY_P]=efi_key_d10+1,[KBD_KEY_LEFT_BRACE]=efi_key_d11+1,[KBD_KEY_RIGHT_BRACE]=efi_key_d12+1,
		[KBD_KEY_BACKSLASH]=efi_key_d13+1,[KEY_A]=efi_key_c1+1,[KBD_KEY_S]=efi_key_c2+1,[KBD_KEY_D]=efi_key_c3+1,
		[KBD_KEY_F]=efi_key_c4+1,[KBD_KEY_G]=efi_key_c5+1,[KBD_KEY_H]=efi_key_c6+1,[KBD_KEY_J]=efi_key_c7+1,
		[KBD_KEY_K]=efi_key_c8+1,[KBD_KEY_L]=efi_key_c9+1,[KBD_KEY_SEMICOLON]=efi_key_c10+1,[KBD_KEY_APOSTROPHE]=efi_key_c11+1,
		[KBD_KEY_102ND]=efi_key_b0+1,[KBD_KEY_Z]=efi_key_b1+1,[KBD_KEY_X]=efi_key_b2+1,[KBD_KEY_C]=efi_key_b3+1,
		[KBD_KEY_V]=efi_key_b4+1,[KBD_KEY_B]=efi_key_b5+1,[KBD_KEY_N]=efi_key_b6+1,[KBD_KEY_M]=efi_key_b7+1,
		[KBD_KEY_COMMA]=efi_key_b8+1,[KBD_KEY_DOT]=efi_key_b9+1,[KBD_KEY_SLASH]=efi_key_b10+1,[KBD_KEY_GRAVE]=efi_key_e0+1,
		[KEY_SPACE]=efi_key_space_bar+1,[KEY_ENTER]=efi_key_enter+1,[KBD_KEY_KP_ENTER]=efi_key_enter+1,
		[KBD_KEY_TAB]=efi_key_tab+1,[KBD_KEY_BACKSPACE]=efi_key_backspace+1,[KEY_ESC]=efi_key_esc+1,[KEY_PAUSE]=efi_key_pause+1,
		[KEY_UP]=efi_key_up_arrow+1,[KEY_DOWN]=efi_key_down_arrow+1,[KEY_LEFT]=efi_key_left_arrow+1,[KEY_RIGHT]=efi_key_right_arrow+1,
		[KEY_INSERT]=efi_key_ins+1,[KEY_DELETE]=efi_key_del+1,[KBD_KEY_HOME]=efi_key_home+1,[KBD_KEY_END]=efi_key_end+1,
		[KBD_KEY_PAGE_UP]=efi_key_page_up+1,[KBD_KEY_PAGE_DOWN]=efi_key_page_dn+1,
		[KBD_KEY_KP_0]=efi_key_zero+1,[KBD_KEY_KP_1]=efi_key_one+1,[KBD_KEY_KP_2]=efi_key_two+1,[KBD_KEY_KP_3]=efi_key_three+1,
		[KBD_KEY_KP_4]=efi_key_four+1,[KBD_KEY_KP_5]=efi_key_five+1,[KBD_KEY_KP_6]=efi_key_six+1,[KBD_KEY_KP_7]=efi_key_seven+1,
		[KBD_KEY_KP_8]=efi_key_eight+1,[KBD_KEY_KP_9]=efi_key_nine+1,[KBD_KEY_KP_DOT]=efi_key_period+1,
		[KBD_KEY_KP_ASTERISK]=efi_key_asterisk+1,[KBD_KEY_KP_SLASH]=efi_key_slash+1,[KEY_KPMINUS]=efi_key_minus+1,
		[KEY_KPPLUS]=efi_key_plus+1,
	};
	if(code>=KBD_KEY_F1&&code<=KBD_KEY_F10)return efi_key_f1+code-KBD_KEY_F1;
	if(code>=KBD_KEY_F11&&code<=KBD_KEY_F12)return efi_key_f11+code-KBD_KEY_F11;
	if(code>=ARRAY_SIZE(positions)||!positions[code])return efi_key_max;
	return positions[code]-1;
}

static const efi_key_descriptor*find_key(const efi_hii_keyboard_layout*layout,efi_key position){
	for(unsigned i=0;i<layout->count;i++){
		const efi_key_descriptor*key=&layout->descriptors[i];
		if(key->key==position&&key->modifier!=EFI_NS_KEY_DEPENDENCY_MODIFIER)return key;
	}
	return NULL;
}

static bool alt_gr_pressed(const efi_hii_keyboard_layout*layout,uint32_t modifiers){
	const efi_key_descriptor*key;
	if(modifiers&EFI_RIGHT_ALT_PRESSED){
		key=find_key(layout,efi_key_a2);
		if(key&&key->modifier==EFI_ALT_GR_MODIFIER)return true;
	}
	if(modifiers&EFI_LEFT_ALT_PRESSED){
		key=find_key(layout,efi_key_left_alt);
		if(key&&key->modifier==EFI_ALT_GR_MODIFIER)return true;
	}
	return false;
}

static uint16_t scan_code(uint16_t modifier){
	switch(modifier){
		case EFI_INSERT_MODIFIER:return SCAN_INSERT;
		case EFI_DELETE_MODIFIER:return SCAN_DELETE;
		case EFI_PAGE_DOWN_MODIFIER:return SCAN_PAGE_DOWN;
		case EFI_PAGE_UP_MODIFIER:return SCAN_PAGE_UP;
		case EFI_HOME_MODIFIER:return SCAN_HOME;
		case EFI_END_MODIFIER:return SCAN_END;
		case EFI_LEFT_ARROW_MODIFIER:return SCAN_LEFT;
		case EFI_RIGHT_ARROW_MODIFIER:return SCAN_RIGHT;
		case EFI_DOWN_ARROW_MODIFIER:return SCAN_DOWN;
		case EFI_UP_ARROW_MODIFIER:return SCAN_UP;
		case EFI_PAUSE_MODIFIER:return SCAN_PAUSE;
		default:
			if(modifier>=EFI_FUNCTION_KEY_ONE_MODIFIER&&modifier<=EFI_FUNCTION_KEY_TWELVE_MODIFIER)
				return SCAN_F1+modifier-EFI_FUNCTION_KEY_ONE_MODIFIER;
			return SCAN_NULL;
	}
}

static void translate(const efi_hii_keyboard_layout*layout,const efi_key_descriptor*key,efi_input_device*device,efi_input_key*out){
	bool shift=device->modifiers&(EFI_LEFT_SHIFT_PRESSED|EFI_RIGHT_SHIFT_PRESSED);
	uint16_t attrs=key->affected_attr;
	out->scan_code=scan_code(key->modifier);
	if(attrs&EFI_AFFECTED_BY_NUM_LOCK){
		if(shift||!(device->toggle&EFI_NUM_LOCK_ACTIVE))return;
		out->scan_code=SCAN_NULL;
	}
	if(out->scan_code)return;
	bool shifted=shift&&(attrs&EFI_AFFECTED_BY_STANDARD_SHIFT);
	if((attrs&EFI_AFFECTED_BY_STANDARD_SHIFT)&&alt_gr_pressed(layout,device->modifiers))
		out->unicode_char=shifted?key->shifted_alt_gr:key->alt_gr;
	else{
		if((attrs&EFI_AFFECTED_BY_CAPS_LOCK)&&(device->toggle&EFI_CAPS_LOCK_ACTIVE))shifted=!shifted;
		out->unicode_char=shifted?key->shifted:key->unicode;
	}
	if(out->unicode_char==0x1b){
		out->scan_code=SCAN_ESC;
		out->unicode_char=CHAR_NULL;
	}
}

static const efi_key_descriptor*composed_key(const efi_hii_keyboard_layout*layout,unsigned dead,efi_key position){
	for(unsigned i=dead;i<layout->count;i++){
		const efi_key_descriptor*key=&layout->descriptors[i];
		if(key->modifier!=EFI_NS_KEY_DEPENDENCY_MODIFIER)break;
		if(key->key==position)return key;
	}
	return NULL;
}

static bool layout_key(const efi_hii_keyboard_layout*layout,efi_input_device*device,unsigned code,bool repeat,efi_input_key*out){
	efi_key position=key_position(code);
	if(position==efi_key_max&&!efi_keyboard_code_supported(code))return false;
	const efi_key_descriptor*key=find_key(layout,position);
	/* Linux maps both backslash positions to KEY_BACKSLASH. */
	if(!key&&position==efi_key_d13)key=find_key(layout,position=efi_key_c12);
	if(key&&key->modifier==EFI_NS_KEY_MODIFIER){
		if(!repeat)device->compose_next=key-layout->descriptors+1;
		return true;
	}
	if(device->compose_next&&!repeat){
		const efi_key_descriptor*composed=composed_key(layout,device->compose_next,position);
		if(composed)key=composed;
		device->compose_next=0;
	}
	if(!key)return false;
	translate(layout,key,device,out);
	return true;
}

bool efi_input_layout_key(efi_input_device*device,unsigned code,bool repeat,efi_input_key*key){
	efi_domain*domain=device->state->domain;
	spinlock_lock(&domain->keyboard_layout_lock);
	if(device->layout_generation!=domain->keyboard_layout_generation){
		device->layout_generation=domain->keyboard_layout_generation;
		device->compose_next=0;
	}
	const efi_hii_keyboard_layout*layout=domain->keyboard_layout;
	bool handled=layout&&layout_key(layout,device,code,repeat,key);
	spinlock_unlock(&domain->keyboard_layout_lock);
	return handled;
}
