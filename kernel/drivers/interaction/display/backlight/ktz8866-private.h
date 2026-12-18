/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef DISPLAY_KTZ8866_PRIVATE_H
#define DISPLAY_KTZ8866_PRIVATE_H

#include <kernel/connections/gpio.h>
#include <kernel/connections/i2c.h>
#include <kernel/core/driver.h>
#include <kernel/interaction/display/backlight.h>
#include <kernel/power/regulator.h>

typedef struct ktz8866_data ktz8866_data;
struct ktz8866_data {
	i2c_client *client;
	device dev;
	regulator *vddpos;
	regulator *vddneg;
	gpio_desc *enable_gpio;
	backlight_device backlight;
	char name[80];
	of_node follower_node;
	ktz8866_data *next;
	ktz8866_data *follower;
	unsigned int users;
	unsigned int brightness;
	bool follower_mode;
	bool has_follower;
	bool vddpos_enabled;
	bool vddneg_enabled;
	bool gpio_requested;
	bool hw_enabled;
	bool retiring;
	bool quiesced;
	bool backlight_registered;
	bool listed;
	bool configured;
};

extern const backlight_ops ktz_backlight_ops;
extern int ktz8866_publish(ktz8866_data *ktz);
extern int ktz8866_cleanup(ktz8866_data *ktz);

#ifdef CONFIG_FULL_SELFTEST
typedef enum ktz8866_cleanup_test_point {
	KTZ8866_CLEANUP_TEST_QUIESCE,
	KTZ8866_CLEANUP_TEST_RESTORE,
} ktz8866_cleanup_test_point;
typedef void (*ktz8866_cleanup_test_hook)(void *context, ktz8866_cleanup_test_point point);
extern void ktz8866_test_set_cleanup_hook(ktz8866_cleanup_test_hook hook, void *context);
extern int ktz8866_test_lock_registry(void);
extern void ktz8866_test_unlock_registry(void);
#endif

#endif
