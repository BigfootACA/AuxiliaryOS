/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef INCLUDE_KERNEL_SOC_INTERCONNECT_H
#define INCLUDE_KERNEL_SOC_INTERCONNECT_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct device device;
typedef struct icc_provider icc_provider;
typedef struct icc_endpoint icc_endpoint;
typedef struct icc_path icc_path;
typedef struct of_phandle_args of_phandle_args;

typedef int(*icc_xlate_fn)(icc_provider*provider,const uint32_t*args,unsigned count,icc_endpoint*endpoint);
typedef int(*icc_set_fn)(
	icc_provider*provider,const icc_path*request,const icc_endpoint*source,const icc_endpoint*destination,
	uint32_t average,uint32_t peak,bool releasing
);

struct icc_endpoint{
	icc_provider*provider;
	void*node;
	uint32_t args[8];
	unsigned args_count;
	uint32_t tag;
};

struct icc_provider{
	device*dev;
	void*of_fdt;
	int of_node;
	unsigned cells;
	icc_xlate_fn xlate;
	icc_set_fn set;
	void**nodes;
	size_t num_nodes;
	void*data;
	icc_provider*next;
	unsigned users;
	bool registered;
	bool unregistering;
	bool of_node_valid;
};

extern int icc_provider_register(icc_provider*provider);
extern int icc_provider_unregister(icc_provider*provider);
extern int icc_provider_onecell_xlate(icc_provider*provider,const uint32_t*args,unsigned count,icc_endpoint*endpoint);

extern icc_path*icc_get(device*consumer,const char*name);
extern icc_path*icc_get_index(device*consumer,unsigned index);
extern icc_path*icc_get_optional(device*consumer,const char*name);
extern icc_path*icc_get_from_args(device*consumer,const of_phandle_args*source,const of_phandle_args*destination);
extern void icc_put(icc_path*path);
extern int icc_set_bw(icc_path*path,uint32_t average,uint32_t peak);
extern int icc_get_bw(icc_path*path,uint32_t*average,uint32_t*peak);
extern int icc_set_tag(icc_path*path,uint32_t tag);

#endif
