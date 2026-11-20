#ifndef KERNEL_DRIVERS_INTERACTION_INPUT_TOUCHSCREEN_NOVATEK_ACPI_GPIO_H
#define KERNEL_DRIVERS_INTERACTION_INPUT_TOUCHSCREEN_NOVATEK_ACPI_GPIO_H

#include<kernel/connections/gpio.h>
#include<kernel/firmware/aml-bytes.h>
#include<kernel/firmware/acpi-dt.h>

bool novatek_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*gpio_path);
#include<kernel/firmware/acpi-dt.h>

bool novatek_add_interrupt(aml_bytes*resources,acpi_dt_context*context,int node,const char*gpio_path);

static inline uint16_t novatek_acpi_gpio_irq_flags(uint32_t flags){
	return AML_RD_GPIO_INT_EDGE|((flags&GPIO_ACTIVE_LOW)?AML_RD_GPIO_INT_ACTIVE_LOW:0);
}

#endif
