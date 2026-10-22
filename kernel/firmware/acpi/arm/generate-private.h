/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_ARM_GENERATE_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_ARM_GENERATE_PRIVATE_H

#include"../description-private.h"
#include"table-layouts.h"
#include<kernel/firmware/acpi-generate.h>
#include<kernel/firmware/acpi-set.h>
#include<kernel/firmware/acpi-resource.h>
#include<kernel/firmware/aml.h>

typedef struct acpi_arm_generation{
	acpi_description_builder*objects;
	acpi_set_builder*tables;
	const acpi_object_description*gic;
	const acpi_object_description*timer;
	const acpi_object_description*firmware;
	const acpi_object_description*console;
	const acpi_object_description*machine;
	const acpi_object_description*aml;
	unsigned cpus;
	unsigned bridges;
	unsigned msi_frames;
}acpi_arm_generation;

extern int acpi_arm_add_fixed(acpi_arm_generation*generation,acpi_table_token dsdt);
extern int acpi_arm_add_madt(acpi_arm_generation*generation);
extern int acpi_arm_add_dsdt(acpi_arm_generation*generation,acpi_table_token*token);
extern int acpi_arm_add_mcfg(acpi_arm_generation*generation);
extern int acpi_arm_add_tables(acpi_arm_generation*generation);
extern int acpi_arm_add_bgrt(acpi_arm_generation*generation);
extern int acpi_arm_aml_integer(aml_node*parent,const char*name,uint64_t value);
extern int acpi_arm_aml_string(aml_node*parent,const char*name,const char*value);
extern int acpi_arm_aml_resources(aml_node*parent,acpi_resources*resources);
extern int acpi_arm_dsdt_pci(acpi_arm_generation*generation,aml_node*scope,const acpi_object_description*object,acpi_object_token token);

#endif
