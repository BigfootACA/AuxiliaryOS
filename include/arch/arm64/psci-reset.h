/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARM64_PSCI_RESET_H
#define ARM64_PSCI_RESET_H
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<libfdt.h>
#include<string.h>
#include<kernel/core/fdt.h>
#include<kernel/soc/firmware/psci-dt.h>

/* The panic path can run before the PSCI device has been probed. */
static inline const char*panic_psci_method(fdt tree){
#define PSCI_RESET_NAME(name,version) name,
	static const char*const compatible[]={PSCI_RESET_DT_MATCHES(PSCI_RESET_NAME)};
#undef PSCI_RESET_NAME
	const char*method;
	int node,length;
	if(!tree||fdt_check_header(tree)!=0)return NULL;
	for(size_t i=0;i<ARRAY_SIZE(compatible);i++){
		node=-1;
		while((node=fdt_node_offset_by_compatible(tree,node,compatible[i]))>=0){
			if(!fdt_is_enabled(tree,node))continue;
			method=fdt_getprop(tree,node,"method",&length);
			if(!method||length!=4)continue;
			if(!memcmp(method,"smc",4)||!memcmp(method,"hvc",4))return method;
		}
	}
	return NULL;
}

#endif
