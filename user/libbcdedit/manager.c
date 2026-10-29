/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"

static const bcd_element_type_entry manager_elements[]={
	{0x24000001,"DisplayOrder"},{0x24000002,"BootSequence"},
	{0x23000003,"DefaultObject"},{0x25000004,"Timeout"},
	{0x26000005,"AttemptResume"},{0x23000006,"ResumeObject"},
	{0x24000010,"ToolsDisplayOrder"},{0x26000020,"DisplayBootMenu"},
	{0x26000021,"NoErrorDisplay"},{0x21000022,"BcdDevice"},
	{0x22000023,"BcdFilePath"},{0x26000028,"ProcessCustomActionsFirst"},
	{0x27000030,"CustomActionsList"},{0x26000031,"PersistBootSequence"},
	{0},
};


static const bcd_element_class_desc manager_class={
	.entries=manager_elements,
	.objects={0x10100001,0x10100002,0x20200001,0x20200002},
};

static void __attribute__((constructor)) manager_register(void){
	bcd_element_class_register(&manager_class);
}
