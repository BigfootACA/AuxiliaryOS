/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/mm/page.h>
#include"private.h"

int acpi_interpreter_region_allocate(size_t size,struct acpi_interpreter_region*region){
	size_t pages;
	unsigned order=0;
	page*pages_allocated;
	if(!size||!region)return EINVAL;
	pages=(size+PAGE_SIZE-1)/PAGE_SIZE;
	while(((size_t)1<<order)<pages)order++;
	if(order>=MAX_ORDER)return E2BIG;
	if(!(pages_allocated=alloc_pages(order)))return ENOMEM;
	*region=(struct acpi_interpreter_region){
		.data=page_to_virt(pages_allocated),
		.physical=page_to_phys(pages_allocated),
		.size=(size_t)PAGE_SIZE<<order,
		.token=pages_allocated,
		.order=order,
	};
	return 0;
}

void acpi_interpreter_region_free(struct acpi_interpreter_region*region){
	if(!region||!region->token)return;
	free_pages(region->token,region->order);
	*region=(struct acpi_interpreter_region){0};
}
