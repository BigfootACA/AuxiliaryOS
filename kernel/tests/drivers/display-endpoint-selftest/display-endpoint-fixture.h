/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TEST_DISPLAY_ENDPOINT_FIXTURE_H
#define KERNEL_TEST_DISPLAY_ENDPOINT_FIXTURE_H

#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

typedef struct display_endpoint_fixture{
	display_device display;
	device dev;
	device parent;
	device_mem resource;
	fdt tree;
	uint8_t tree_storage[1024] __attribute__((aligned(8)));
	display_mode modes[2];
	uint8_t pixels[64];
	unsigned mode_calls;
	unsigned flush_calls;
	area flushed;
	bool fail_mode;
	bool deny_remove;
}display_endpoint_fixture;

extern bool display_endpoint_test_check(bool success,const char*description);
extern display_endpoint_fixture*display_endpoint_test_create(const char*id);
extern display_endpoint_fixture*display_endpoint_test_create_identity(
	const char*id,const char*connector_key,display_endpoint_role role,
	display_endpoint_scanout scanout
);
extern void display_endpoint_test_destroy(display_endpoint_fixture*fixture);
extern void display_endpoint_test_lifetime(void);
extern void display_endpoint_test_edid(void);
extern void display_endpoint_test_bridge_edid(void);
extern void display_endpoint_test_qcom_dp_edid(void);

#endif
