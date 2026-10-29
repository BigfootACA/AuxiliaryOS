/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"

static const bcd_element_type_entry memdiag_elements[]={
	{0x25000001,"PassCount"},{0x25000003,"FailureCount"},{0},
};


static const bcd_element_class_desc memdiag_class={
	.entries=memdiag_elements,
	.objects={0x10200005,0x20200005},
};

static void __attribute__((constructor)) memdiag_register(void){
	bcd_element_class_register(&memdiag_class);
}
