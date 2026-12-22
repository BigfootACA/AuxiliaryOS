#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_TOUCHSCREEN_NOVATEK_ACPI_GPIO_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_TOUCHSCREEN_NOVATEK_ACPI_GPIO_H

#include<kernel/firmware/aml-bytes.h>
#include<kernel/firmware/acpi-dt.h>

extern bool novatek_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*gpio_path);

#endif
