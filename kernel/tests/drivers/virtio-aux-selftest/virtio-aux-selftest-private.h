/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TESTS_DRIVERS_VIRTIO_AUX_SELFTEST_PRIVATE_H
#define _KERNEL_TESTS_DRIVERS_VIRTIO_AUX_SELFTEST_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>

#define TEST_VIRTIO_ID_I2C  34
#define TEST_VIRTIO_ID_GPIO 41
#define TEST_VIRTIO_ID_SPI  45

#define TEST_I2C_FAIL_NEXT BIT(0)
#define TEST_I2C_M_RD      BIT(1)
#define TEST_I2C_READ_PEC  0xb6

#define TEST_GPIO_GET_DIRECTION 0x0002
#define TEST_GPIO_SET_DIRECTION 0x0003
#define TEST_GPIO_GET_VALUE     0x0004
#define TEST_GPIO_SET_VALUE     0x0005

#define TEST_GPIO_DIR_NONE 0
#define TEST_GPIO_DIR_OUT  1
#define TEST_GPIO_DIR_IN   2

#define TEST_SPI_CPHA_0 BIT(0)
#define TEST_SPI_CPHA_1 BIT(1)
#define TEST_SPI_CPOL_0 BIT(2)
#define TEST_SPI_CPOL_1 BIT(3)
#define TEST_SPI_CS_HIGH BIT(4)
#define TEST_SPI_LSB_FIRST BIT(5)
#define TEST_SPI_LOOP BIT(6)

enum aux_test_kind{
	AUX_TEST_I2C,
	AUX_TEST_SPI,
	AUX_TEST_GPIO,
};

typedef struct test_i2c_header{
	uint16_t addr;
	uint16_t padding;
	uint32_t flags;
}cdecl_attr_packed test_i2c_header;

typedef struct test_spi_config{
	uint8_t cs_max_number;
	uint8_t cs_change_supported;
	uint8_t tx_nbits_supported;
	uint8_t rx_nbits_supported;
	uint32_t bits_per_word_mask;
	uint32_t mode_func_supported;
	uint32_t max_freq_hz;
	uint32_t max_word_delay_ns;
	uint32_t max_cs_setup_ns;
	uint32_t max_cs_hold_ns;
	uint32_t max_cs_inactive_ns;
}cdecl_attr_packed test_spi_config;

typedef struct test_spi_header{
	uint8_t chip_select_id;
	uint8_t bits_per_word;
	uint8_t cs_change;
	uint8_t tx_nbits;
	uint8_t rx_nbits;
	uint8_t reserved[3];
	uint32_t mode;
	uint32_t freq;
	uint32_t word_delay_ns;
	uint32_t cs_setup_ns;
	uint32_t cs_delay_hold_ns;
	uint32_t cs_change_delay_inactive_ns;
}cdecl_attr_packed test_spi_header;

typedef struct test_gpio_config{
	uint16_t ngpio;
	uint8_t padding[2];
	uint32_t gpio_names_size;
}cdecl_attr_packed test_gpio_config;

typedef struct test_gpio_request{
	uint16_t type;
	uint16_t gpio;
	uint32_t value;
}cdecl_attr_packed test_gpio_request;

static_assert(sizeof(test_i2c_header)==8,"test VirtIO I2C header layout mismatch");
static_assert(sizeof(test_spi_config)==32,"test VirtIO SPI config layout mismatch");
static_assert(sizeof(test_spi_header)==32,"test VirtIO SPI header layout mismatch");
static_assert(sizeof(test_gpio_config)==8,"test VirtIO GPIO config layout mismatch");
static_assert(sizeof(test_gpio_request)==8,"test VirtIO GPIO request layout mismatch");

struct aux_test_chain{
	void*ptr[4];
	uint32_t len[4];
	uint16_t flags[4];
	unsigned count;
};

struct aux_test_transport{
	virtio_device vdev;
	work_struct irq_work;
	device dev;
	enum aux_test_kind kind;
	uint64_t features;
	uint64_t driver_features;
	uint8_t status;
	uint8_t config[sizeof(test_spi_config)];
	size_t config_size;
	uint16_t qsize;
	uint16_t seen_avail;
	uint16_t used_idx;
	bool queue_ready;
	bool backend_error;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	unsigned requests;
	int i2c_fail_at;
	uint16_t i2c_addr[2];
	uint32_t i2c_flags[2];
	uint8_t i2c_last_write[I2C_SMBUS_BLOCK_MAX+3];
	uint32_t i2c_last_write_len;
	bool i2c_reply_pec;
	bool i2c_bad_pec;
	bool i2c_hold_after_first;
	bool i2c_sync_irq;
	unsigned i2c_held;
	test_spi_header spi_header;
	uint8_t gpio_direction[4];
	uint8_t gpio_value[4];
};

extern size_t aux_passed;
extern size_t aux_failed;
extern void aux_check(bool ok,const char*what);
extern void aux_init(struct aux_test_transport*t,enum aux_test_kind kind,uint32_t device_id,const char*name);

#endif
