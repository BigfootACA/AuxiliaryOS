/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_VIDEO_SELFTEST_PRIVATE_H
#define KERNEL_TESTS_VIDEO_SELFTEST_PRIVATE_H

#define TAG "video-test"
#include <defines.h>
#include <kernel/tests/selftest.h>
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/of.h>
#include <kernel/core/spinlock.h>
#include <kernel/core/driver.h>
#include <kernel/video/area.h>
#include <kernel/video/color.h>
#include <kernel/video/font.h>
#include <kernel/video/screen.h>
#include <kernel/video/console.h>
#include <kernel/video/window.h>
#include <kernel/video/seat.h>
#include <kernel/interaction/display/display.h>

#define DISPLAY_TEST_LAYER_CAPACITY 96

typedef struct display_test_state{
	display_device display;
	display_mode modes[3];
	area flushed;
	area composed;
	uint32_t layer_order[DISPLAY_TEST_LAYER_CAPACITY];
	const void*layer_buffers[DISPLAY_TEST_LAYER_CAPACITY];
	size_t composed_layers;
	unsigned set_calls;
	unsigned flush_calls;
	unsigned compose_calls;
	unsigned storage_changes;
	unsigned busy_flushes;
	unsigned busy_after_success;
	bool fail_flush;
	bool fail_compose;
	bool busy;
	/* Cleared once by the flush hook, to stand in for a concurrent owner
	 * of a layer flush finishing while a composition is in flight. */
	screen*clear_flushing;
}display_test_state;

extern size_t video_passed;
extern size_t video_failed;
extern display_driver display_test_driver;
extern display_driver display_hardware_test_driver;
extern void video_check(bool ok,const char*what);
#define passed video_passed
#define failed video_failed
#define check video_check
extern void display_test_storage_changed(display_layer*layer,const void*owner);
/*
 * A test display lives in the test's frame or allocation: it is unregistered
 * before that goes, or the display inventory keeps an endpoint on a device
 * that no longer exists, for the next reader of the inventory to fault on.
 */
extern void display_test_release(display_device*display);
extern uint8_t*screen_pixel(screen*scr,size_t x,size_t y);
extern void test_area(void);
extern void test_color(void);
extern void test_console_scroll(void);
extern void test_display_framework(void);
extern void test_display_refresh_modes(void);
extern void test_display_frame_events(void);
extern void test_display_frame_bus(void);
extern void test_display_frame_unplug(void);
extern void test_window_endpoint_property(void);
extern void test_display_present(void);
extern void test_display_present_edges(void);
extern void test_display_present_bus(void);
extern void test_display_fenced_scanout_bo(void);
extern void test_display_hardware_layers(void);
extern void test_display_owned_layer(void);
extern void test_display_rotation(void);
extern void test_window_seat_rotation(void);
void test_blit2d_engine(void);
extern void test_gfx2d(void);
extern void test_gfx2d_cpu(void);
extern void test_gfx2d_paint(void);
extern void test_gfx2d_bus(void);
extern void test_display_primary_scanout(void);
extern void test_display_software_layers(void);
extern void test_drawing(void);
extern void test_window_compositor(void);
extern void test_window_snapshot(void);
extern void test_window_borders(void);
extern void test_window_dynamic_layers(void);
extern void test_window_desktops(void);
extern void test_window_update_retry(void);
extern void test_window_visible_busy_state(void);
extern void test_window_present_busy_retry(void);
extern void test_window_clipboard(void);
extern void test_window_accessibility(void);
extern void test_window_device_input(void);
extern void test_window_input_secure_tag(void);
extern void test_window_seat_routing(void);
extern void test_kiosk_guard(void);
extern void test_window_safe_area(void);
extern void test_bootlogo_handoff(void);
extern void test_window_bufferqueue(void);

#endif
