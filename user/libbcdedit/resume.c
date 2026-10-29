/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"

static const bcd_element_type_entry resume_elements[]={
	{0x21000001,"Reserved1"},{0x22000002,"Reserved2"},
	{0x26000003,"UseCustomSettings"},{0x21000005,"AssociatedOsDevice"},
	{0x26000006,"DebugOptionEnabled"},{0x25000008,"BootMenuPolicy"},{0},
};


static const bcd_element_class_desc resume_class={
	.entries=resume_elements,
	.objects={0x10200004,0x20200004},
};

static void __attribute__((constructor)) resume_register(void){
	bcd_element_class_register(&resume_class);
}
