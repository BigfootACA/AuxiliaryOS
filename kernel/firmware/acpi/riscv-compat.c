#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/firmware/acpi-dt.h>
#include<kernel/firmware/acpi-description.h>
int acpi_dt_index_build(const void*fdt){(void)fdt;return -1;}
void acpi_dt_index_release(void){}
int acpi_dt_node_by_alias(const void*fdt,const char*alias){(void)fdt;(void)alias;return -1;}
int acpi_namespace_record(acpi_namespace*namespace,int node,const char*scope,const char*name){(void)namespace;(void)node;(void)scope;(void)name;return -1;}
int acpi_namespace_record_verbatim(acpi_namespace*namespace,int node,const char*scope,const char*name){(void)namespace;(void)node;(void)scope;(void)name;return -1;}
const char*acpi_namespace_lookup(const acpi_namespace*namespace,int node){(void)namespace;(void)node;return NULL;}
bool acpi_dt_is_enabled(const void*fdt,int node){(void)fdt;(void)node;return false;}
bool acpi_dt_is_coherent(const void*fdt,int node){(void)fdt;(void)node;return false;}
bool acpi_dt_is_mmio(const void*fdt,int node){(void)fdt;(void)node;return false;}
int acpi_dt_parent(const void*fdt,int node){(void)fdt;(void)node;return -1;}
int acpi_dt_find_compatible(const void*fdt,const char*compatible){(void)fdt;(void)compatible;return -1;}
int acpi_dt_next_compatible(const void*fdt,int after,const char*compatible){(void)fdt;(void)after;(void)compatible;return -1;}
const uint32_t*acpi_dt_gpio_cells(const void*fdt,int node,const char*name,const char*vendor){(void)fdt;(void)node;(void)name;(void)vendor;return NULL;}
int acpi_dt_get_reg_by_name(const void*fdt,int node,const char*name,uint64_t*base,uint64_t*size){(void)fdt;(void)node;(void)name;(void)base;(void)size;return -1;}
int acpi_dt_get_interrupt(const void*fdt,int node,size_t index,uint32_t*gsi,uint32_t*flags){(void)fdt;(void)node;(void)index;(void)gsi;(void)flags;return -1;}
size_t acpi_dt_interrupt_count(const void*fdt,int node){(void)fdt;(void)node;return 0;}
int acpi_dt_next_owned(acpi_dt_context*context,const driver_acpi_ops*ops,int after){(void)context;(void)ops;(void)after;return -1;}
void dsdt_add_dependencies(aml_bytes*device,const char*const*paths,size_t count){(void)device;(void)paths;(void)count;}
void dsdt_add_dependency(aml_bytes*device,const char*path){(void)device;(void)path;}
void dsdt_add_tree_path(aml_bytes*device,const void*fdt,int node){(void)device;(void)fdt;(void)node;}
void dsdt_add_tree_compatible_id(aml_bytes*device){(void)device;}
bool dsdt_add_gpio_property(aml_bytes*resources,aml_bytes*property,acpi_dt_context*context,int node,const char*name,const char*self,size_t index){(void)resources;(void)property;(void)context;(void)node;(void)name;(void)self;(void)index;return false;}
int dsdt_add_dt_resources(aml_bytes*resources,const void*fdt,int node){(void)resources;(void)fdt;(void)node;return -1;}
void dsdt_add_device_properties(aml_bytes*device,const void*fdt,int node){(void)device;(void)fdt;(void)node;}
bool dsdt_add_resource_device(aml_bytes*scope,acpi_dt_context*context,int node,const char*name){(void)scope;(void)context;(void)node;(void)name;return false;}
bool scmi_acpi_claim_mailbox(acpi_dt_context*context,int node){(void)context;(void)node;return false;}
