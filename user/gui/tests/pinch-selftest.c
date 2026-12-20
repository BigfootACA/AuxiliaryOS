/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/gesture.h>
#include <stdio.h>

static unsigned failures;

static void check(bool cond, const char *msg)
{
	if (cond)
		return;
	failures++;
	printf("FAIL: %s\n", msg);
}

static struct window_event touch_evt(
	uint32_t type, uint32_t slot, int64_t x, int64_t y
)
{
	return (struct window_event){
		.type = type,
		.input = {
			.source_kind = WINDOW_INPUT_SOURCE_TOUCHSCREEN,
			.slot = slot,
			.local_x = x,
			.local_y = y,
		},
	};
}

int main(void)
{
	gui_pinch_state state;
	gui_pinch_result res;
	struct window_event e;

	gui_pinch_init(&state);

	e = touch_evt(WINDOW_EVENT_TOUCH_DOWN, 0, 100, 100);
	check(!gui_pinch_feed(&state, &e, &res) && res.phase == GUI_PINCH_NONE,
	      "single finger does not start pinch");

	e = touch_evt(WINDOW_EVENT_TOUCH_DOWN, 1, 200, 100);
	check(gui_pinch_feed(&state, &e, &res) &&
	      res.phase == GUI_PINCH_BEGIN &&
	      res.center_x == 150 && res.center_y == 100,
	      "second finger starts pinch at midpoint");

	e = touch_evt(WINDOW_EVENT_TOUCH_MOTION, 1, 300, 100);
	check(gui_pinch_feed(&state, &e, &res) &&
	      res.phase == GUI_PINCH_UPDATE &&
	      res.scale > 1.99 && res.scale < 2.01 &&
	      res.delta_x == 50 && res.delta_y == 0,
	      "doubling finger span reports 2.0 scale and pan delta");

	e = touch_evt(WINDOW_EVENT_TOUCH_UP, 1, 300, 100);
	check(gui_pinch_feed(&state, &e, &res) && res.phase == GUI_PINCH_END,
	      "lifting finger ends pinch");

	e = touch_evt(WINDOW_EVENT_TOUCH_MOTION, 0, 110, 110);
	check(!gui_pinch_feed(&state, &e, &res) && res.phase == GUI_PINCH_NONE,
	      "remaining single finger no longer consumes as pinch");

	if (failures) {
		printf("gui-pinch-selftest: %u failures\n", failures);
		return 1;
	}
	printf("gui-pinch-selftest: ok\n");
	return 0;
}
