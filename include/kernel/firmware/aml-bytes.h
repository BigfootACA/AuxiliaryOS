/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_AML_BYTES_H
#define KERNEL_FIRMWARE_AML_BYTES_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

/*
 * Append-only AML encoder. A body is built first and then wrapped by its
 * parent (device, method, package), so lengths are always known when written.
 * The first failure sticks in @error; later calls do nothing and wrapping a
 * failed buffer propagates it, so callers check once at the end.
 */
typedef struct aml_bytes{
	uint8_t*data;
	size_t size;
	size_t capacity;
	int error;
}aml_bytes;

#define AML_MAX_ARGS 7
#define AML_MAX_LOCALS 8

#define AML_RD_GPIO_INT_EDGE (1U<<0)
#define AML_RD_GPIO_INT_ACTIVE_LOW (1U<<1)
#define AML_RD_GPIO_INT_ACTIVE_BOTH (1U<<2)
#define AML_RD_GPIO_INT_SHARED (1U<<3)
#define AML_RD_GPIO_INT_WAKE (1U<<4)
#define AML_RD_GPIO_PULL_UP 0x01
#define AML_RD_GPIO_PULL_DOWN 0x02

#define AML_RD_SPACE_MEMORY 0
#define AML_RD_SPACE_IO 1
#define AML_RD_SPACE_BUS 2
#define AML_RD_SPACE_PRODUCER 0
#define AML_RD_SPACE_CONSUMER (1U<<0)
#define AML_RD_SPACE_SUB_DECODE (1U<<1)
#define AML_RD_SPACE_MIN_FIXED (1U<<2)
#define AML_RD_SPACE_MAX_FIXED (1U<<3)
#define AML_RD_MEMORY_READ_WRITE (1U<<0)
#define AML_RD_MEMORY_CACHEABLE (1U<<1)
#define AML_RD_MEMORY_PREFETCHABLE (3U<<1)
#define AML_RD_REGISTER_SYSTEM_MEMORY 0x00
#define AML_RD_REGISTER_FUNCTIONAL 0x7f

#define AML_RD_UART_FLOW_HARDWARE 0x01
#define AML_RD_UART_STOP_ONE 0x04
#define AML_RD_UART_DATA_EIGHT 0x30
#define AML_RD_UART_LINE_RTS (1U<<7)
#define AML_RD_UART_LINE_CTS (1U<<6)

#define AML_RD_INT_CONSUMER (1U<<0)
#define AML_RD_INT_EDGE (1U<<1)
#define AML_RD_INT_ACTIVE_LOW (1U<<2)
#define AML_RD_INT_SHARED (1U<<3)
#define AML_RD_INT_WAKE_CAPABLE (1U<<4)

#define AML_FIELD_ACCESS_NONE 0x00
#define AML_FIELD_ACCESS_BYTE 0x01
#define AML_FIELD_ACCESS_BUFFER 0x05
#define AML_FIELD_ATTRIB_RAW_BYTES 0x0e
#define AML_FIELD_LOCK 0x10

typedef enum aml_dsm_return_kind{
	AML_DSM_RETURN_BUFFER,
	AML_DSM_RETURN_INTEGER,
	AML_DSM_RETURN_PACKAGE,
	AML_DSM_RETURN_METHOD,
}aml_dsm_return_kind;

typedef struct aml_dsm_function{
	uint8_t function;
	aml_dsm_return_kind kind;
	const uint8_t*bytes;
	size_t size;
	uint64_t value;
	const uint32_t*integers;
	size_t integer_count;
	const char*method;
}aml_dsm_function;

typedef struct aml_field_entry{
	const char*name;
	uint32_t byte_offset;
}aml_field_entry;

typedef struct aml_field_unit{
	const char*name;
	uint32_t bits;
}aml_field_unit;

extern void aml_bytes_init(aml_bytes*bytes);
extern void aml_bytes_free(aml_bytes*bytes);
extern void aml_bytes_append(aml_bytes*bytes,const void*data,size_t size);
extern void aml_bytes_append_byte(aml_bytes*bytes,uint8_t value);
extern void aml_bytes_append_bytes(aml_bytes*bytes,const aml_bytes*source);

/* Data objects and names. Paths use '.' between segments; short segments
 * are padded with '_'. */
extern void aml_gen_pkg_length(aml_bytes*bytes,size_t payload);
extern void aml_gen_field_length(aml_bytes*bytes,size_t bits);
extern void aml_gen_integer(aml_bytes*bytes,uint64_t value);
extern void aml_gen_name_string(aml_bytes*bytes,const char*path);
extern void aml_gen_name_integer(aml_bytes*bytes,const char*path,uint64_t value);
extern void aml_gen_name_qword(aml_bytes*bytes,const char*path,uint64_t value);
extern void aml_gen_name_bytes(aml_bytes*bytes,const char*path,const aml_bytes*value);
extern void aml_gen_name_string8(aml_bytes*bytes,const char*path,const char*value);
extern void aml_gen_name_unicode(aml_bytes*bytes,const char*path,const char*value);
extern void aml_gen_name_resources(aml_bytes*bytes,const char*path,const aml_bytes*resources);
extern void aml_gen_string(aml_bytes*bytes,const char*value);
extern void aml_gen_buffer(aml_bytes*bytes,const void*data,size_t size);
extern void aml_gen_sized_buffer(aml_bytes*bytes,size_t size);
extern void aml_gen_resources(aml_bytes*bytes,const aml_bytes*resources);
extern void aml_gen_package(aml_bytes*bytes,size_t count,const aml_bytes*elements);
extern void aml_gen_alias(aml_bytes*bytes,const char*source,const char*alias);
extern void aml_gen_device(aml_bytes*bytes,const char*path,const aml_bytes*body);
extern void aml_gen_thermal_zone(aml_bytes*bytes,const char*path,const aml_bytes*body);
extern void aml_gen_power_resource(aml_bytes*bytes,const char*path,uint8_t level,uint16_t order,const aml_bytes*body);
extern void aml_gen_scope(aml_bytes*bytes,const char*path,const aml_bytes*body);
extern void aml_gen_uuid(aml_bytes*bytes,const char*uuid);

/* Resource descriptors, without the end tag. */
extern void aml_gen_rd_memory32_fixed(aml_bytes*bytes,bool writable,uint32_t base,uint32_t length);
extern void aml_gen_rd_register(aml_bytes*bytes,uint8_t space,uint8_t width,uint8_t offset,uint64_t address,uint8_t access);
extern void aml_gen_rd_qword_space(
	aml_bytes*bytes,uint8_t type,uint8_t general,uint8_t specific,
	uint64_t minimum,uint64_t maximum,uint64_t translation,uint64_t length
);
extern void aml_gen_rd_word_space(
	aml_bytes*bytes,uint8_t type,uint8_t general,uint8_t specific,
	uint16_t minimum,uint16_t maximum,uint16_t translation,uint16_t length
);
extern void aml_gen_rd_interrupt(aml_bytes*bytes,uint8_t flags,const uint32_t*interrupts,size_t count);
extern void aml_gen_rd_gpio_io(aml_bytes*bytes,uint16_t pin,bool active_low,const char*controller);
extern void aml_gen_rd_gpio_input(aml_bytes*bytes,uint16_t pin,uint8_t pull,const char*controller);
extern void aml_gen_rd_gpio_int(
	aml_bytes*bytes,uint16_t pin,uint16_t flags,uint8_t pull,const char*controller,
	const uint8_t*vendor,uint16_t vendor_length
);
extern void aml_gen_rd_i2c(aml_bytes*bytes,uint16_t address,uint32_t speed,const char*controller);
extern void aml_gen_rd_spi(
	aml_bytes*bytes,uint16_t select,uint32_t speed,uint8_t bits,uint8_t phase,uint8_t polarity,const char*controller
);
extern void aml_gen_rd_uart(aml_bytes*bytes,uint32_t baud,uint16_t flags,uint8_t lines,uint16_t fifo,const char*controller);

/* Code. */
extern void aml_gen_method(aml_bytes*bytes,const char*path,uint8_t arguments,bool serialized,const aml_bytes*body);
extern void aml_gen_arg(aml_bytes*bytes,uint8_t index);
extern void aml_gen_local(aml_bytes*bytes,uint8_t index);
extern void aml_gen_name_ref(aml_bytes*bytes,const char*path);
extern void aml_gen_return(aml_bytes*bytes,const aml_bytes*value);
extern void aml_gen_if_else(aml_bytes*bytes,const aml_bytes*predicate,const aml_bytes*then,const aml_bytes*otherwise);
extern void aml_gen_equal(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right);
extern void aml_gen_not_equal(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right);
extern void aml_gen_and(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right,const aml_bytes*target);
extern void aml_gen_or(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right,const aml_bytes*target);
extern void aml_gen_store(aml_bytes*bytes,const aml_bytes*source,const aml_bytes*target);
extern void aml_gen_index(aml_bytes*bytes,const aml_bytes*source,const aml_bytes*index,const aml_bytes*target);
extern void aml_gen_shift_right(aml_bytes*bytes,const aml_bytes*operand,const aml_bytes*count,const aml_bytes*target);
extern void aml_gen_notify(aml_bytes*bytes,const aml_bytes*object,const aml_bytes*value);
extern void aml_gen_to_integer(aml_bytes*bytes,const aml_bytes*source);
extern void aml_gen_land(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right);
extern void aml_gen_lnot(aml_bytes*bytes,const aml_bytes*operand);
extern void aml_gen_greater(aml_bytes*bytes,const aml_bytes*left,const aml_bytes*right);
extern void aml_gen_increment(aml_bytes*bytes,const aml_bytes*target);
extern void aml_gen_object_type(aml_bytes*bytes,const aml_bytes*object);
extern void aml_gen_size_of(aml_bytes*bytes,const aml_bytes*object);
extern void aml_gen_deref_of(aml_bytes*bytes,const aml_bytes*reference);
extern void aml_gen_byte_at(aml_bytes*bytes,const aml_bytes*source,uint64_t index);
extern void aml_gen_mutex(aml_bytes*bytes,const char*path,uint8_t sync_level);
extern void aml_gen_acquire(aml_bytes*bytes,const char*mutex,uint16_t timeout);
extern void aml_gen_release(aml_bytes*bytes,const char*mutex);
extern void aml_gen_create_dword_field(aml_bytes*bytes,const aml_bytes*source,uint32_t index,const char*name);
extern void aml_gen_create_byte_field(aml_bytes*bytes,const aml_bytes*source,uint32_t index,const char*name);
extern void aml_gen_create_field(aml_bytes*bytes,const aml_bytes*source,uint32_t bit,uint32_t bits,const char*name);
extern void aml_gen_current_resources(aml_bytes*bytes,const aml_bytes*resources);
extern void aml_gen_dsm(aml_bytes*bytes,const char*uuid,const aml_dsm_function*functions,size_t count);
/* @control is the capabilities DWORD carrying the negotiated bits. */
extern void aml_gen_osc(aml_bytes*bytes,const char*uuid,uint64_t revision,size_t control,uint32_t grant);
extern void aml_gen_operation_region(aml_bytes*bytes,const char*name,uint8_t space,uint64_t offset,uint64_t length);
extern void aml_gen_field(aml_bytes*bytes,const char*region,const aml_field_entry*entries,size_t count);
extern void aml_gen_field_units(aml_bytes*bytes,const char*region,uint8_t flags,const aml_field_unit*units,size_t count);
extern void aml_gen_connection_field(
	aml_bytes*bytes,const char*region,uint8_t flags,const aml_bytes*connection,
	uint8_t access_type,uint8_t access_attrib,uint8_t access_length,const char*name,size_t bits
);
extern void aml_gen_sleep(aml_bytes*bytes,uint64_t milliseconds);

#endif
