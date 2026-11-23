/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "video-selftest-private.h"

static int video_selftest(void){
	passed=0,failed=0;
	log_debug("=== video self test start ===");
	test_area();
	test_color();
	test_drawing();
	test_console_scroll();
	test_display_framework();
	test_display_refresh_modes();
	test_display_frame_events();
	test_display_frame_bus();
	test_display_frame_unplug();
	test_window_endpoint_property();
	test_display_present();
	test_display_present_edges();
	test_display_present_bus();
	test_display_fenced_scanout_bo();
	test_display_software_layers();
	test_display_hardware_layers();
	test_display_primary_scanout();
	test_display_owned_layer();
	test_display_rotation();
	test_blit2d_engine();
	test_gfx2d();
	test_gfx2d_cpu();
	test_gfx2d_paint();
	test_gfx2d_bus();
	test_window_snapshot();
	test_window_compositor();
	test_window_borders();
	test_window_dynamic_layers();
	test_window_desktops();
	test_window_update_retry();
	test_window_visible_busy_state();
	test_window_present_busy_retry();
	test_window_clipboard();
	test_window_accessibility();
	test_window_device_input();
	test_window_input_secure_tag();
	test_window_seat_routing();
	test_kiosk_guard();
	test_window_safe_area();
#ifdef CONFIG_FULL_SELFTEST
	test_bootlogo_handoff();
#endif
	test_window_seat_rotation();
	test_window_bufferqueue();
	log_info("=== video self test done: %"FMT_S" passed, %"FMT_S" failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(video,"video","video self test",video_selftest,SELFTEST_DEFAULT);
