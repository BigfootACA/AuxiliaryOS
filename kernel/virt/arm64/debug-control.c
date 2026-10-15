/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Minimal owned debug control state, independent of physical comparators. */
#include<arch/arm64/virt-cpu.h>
#include<errno.h>

int arm64_guest_debug_access(arm64_guest_debug*state,uint16_t reg,uint64_t*value,bool write,bool migration){
	if(!state||!value)return EINVAL;
	uint64_t*control;
	switch((arm64_guest_debug_register)reg){
		case GUEST_OSDLR:
			/* As in Linux KVM, OS double-lock is RAZ/WI. */
			if(!write)*value=0;
			return 0;
		case GUEST_MDSCR:control=&state->mdscr;break;
		case GUEST_MDCCINT:control=&state->mdccint;break;
		case GUEST_OSLAR:
			if(!write)return EACCES;
			state->os_lock=!!(*value&1);
			return 0;
		case GUEST_OSLSR:
			if(write){
				if(!migration)return EACCES;
				if((*value&~UINT64_C(2))!=8)return EINVAL;
				state->os_lock=!!(*value&2);
			}else *value=8|(state->os_lock?2:0);
			return 0;
		default:return ENOENT;
	}
	if(write)*control=*value;
	else *value=*control;
	return 0;
}
