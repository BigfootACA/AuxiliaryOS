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
int dsdt_add_registers(aml_bytes*resources,const void*fdt,int node){(void)resources;(void)fdt;(void)node;return -1;}
int dsdt_add_register_span(aml_bytes*resources,const void*fdt,int node){(void)resources;(void)fdt;(void)node;return -1;}
int dsdt_add_interrupts(aml_bytes*resources,const void*fdt,int node){(void)resources;(void)fdt;(void)node;return -1;}
bool dsdt_add_processor_lpi(aml_bytes*body,acpi_dt_context*context,int cpu,size_t cluster,size_t seat){(void)body;(void)context;(void)cpu;(void)cluster;(void)seat;return false;}
bool dsdt_add_container_lpi(aml_bytes*body,acpi_dt_context*context,int cpu,uint32_t level,size_t cluster){(void)body;(void)context;(void)cpu;(void)level;(void)cluster;return false;}
void dsdt_add_dependencies(aml_bytes*device,const char*const*paths,size_t count){(void)device;(void)paths;(void)count;}
void dsdt_add_dependency(aml_bytes*device,const char*path){(void)device;(void)path;}
void dsdt_add_tree_path(aml_bytes*device,const void*fdt,int node){(void)device;(void)fdt;(void)node;}
void dsdt_add_coherency(aml_bytes*device,const void*fdt,int node){(void)device;(void)fdt;(void)node;}
void dsdt_add_tree_compatible_id(aml_bytes*device){(void)device;}
bool dsdt_add_gpio_property(aml_bytes*resources,aml_bytes*property,acpi_dt_context*context,int node,const char*name,const char*self,size_t index){(void)resources;(void)property;(void)context;(void)node;(void)name;(void)self;(void)index;return false;}
int dsdt_add_dt_resources(aml_bytes*resources,const void*fdt,int node){(void)resources;(void)fdt;(void)node;return -1;}
void dsdt_add_device_properties(aml_bytes*device,const void*fdt,int node){(void)device;(void)fdt;(void)node;}
void dsdt_add_device_properties_ex(aml_bytes*device,const void*fdt,int node,const aml_bytes*extra,size_t extra_count){(void)device;(void)fdt;(void)node;(void)extra;(void)extra_count;}
void dsdt_add_device_properties_full(aml_bytes*device,const void*fdt,int node,const aml_bytes*extra,size_t extra_count,const aml_bytes*children,size_t child_count){(void)device;(void)fdt;(void)node;(void)extra;(void)extra_count;(void)children;(void)child_count;}
size_t dsdt_add_child_nodes(aml_bytes*device,aml_bytes*links,const void*fdt,int node){(void)device;(void)links;(void)fdt;(void)node;return 0;}
bool dsdt_add_reference_property(aml_bytes*property,acpi_dt_context*context,int node,const char*name,const char*cells){(void)property;(void)context;(void)node;(void)name;(void)cells;return false;}
bool dsdt_add_tree_property(aml_bytes*property,const void*fdt,int node,const char*name){(void)property;(void)fdt;(void)node;(void)name;return false;}
bool dsdt_add_cells_property(aml_bytes*property,const void*fdt,int node,const char*name){(void)property;(void)fdt;(void)node;(void)name;return false;}
void dsdt_add_compatible_ids(aml_bytes*device,const char*first){(void)device;(void)first;}
void dsdt_add_tree_hardware_id(aml_bytes*device,acpi_dt_context*context){(void)device;(void)context;}
void dsdt_add_tree_only_status(aml_bytes*device){(void)device;}
bool dsdt_add_resource_device(aml_bytes*scope,acpi_dt_context*context,int node,const char*name){(void)scope;(void)context;(void)node;(void)name;return false;}
bool dsdt_add_serial_bus_controller(aml_bytes*scope,acpi_dt_context*context,int node,size_t index,const char*prefix,const char*shorter,const dsdt_serial_bus_part*parts,size_t part_count){(void)scope;(void)context;(void)node;(void)index;(void)prefix;(void)shorter;(void)parts;(void)part_count;return false;}
void dsdt_report_serial_bus(const char*prefix,size_t found,size_t published){(void)prefix;(void)found;(void)published;}
bool scmi_acpi_claim_mailbox(acpi_dt_context*context,int node){(void)context;(void)node;return false;}
bool acpi_dt_find_reserved_region(const void*fdt,const char*name,const char*compatible,struct acpi_dt_reserved_region*region){(void)fdt;(void)name;(void)compatible;(void)region;return false;}
void dsdt_add_properties(aml_bytes*device,const aml_bytes*properties,size_t count){(void)device;(void)properties;(void)count;}
bool dsdt_add_reserved_region_property(aml_bytes*properties,const void*fdt,const char*key,const char*name,const char*compatible){(void)properties;(void)fdt;(void)key;(void)name;(void)compatible;return false;}
size_t dsdt_add_standard_properties(aml_bytes*properties,const void*fdt,int node){(void)properties;(void)fdt;(void)node;return 0;}
dsdt_hid dsdt_soc_hid(const void*fdt,const char*hid){(void)fdt;(void)hid;return (dsdt_hid){0};}
