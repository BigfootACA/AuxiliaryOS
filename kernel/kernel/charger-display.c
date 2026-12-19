// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <kernel/core/driver.h>
#include <kernel/video/font.h>
#include <kernel/interaction/display/display-endpoint.h>
#include <kernel/power/charger-mode.h>

static const color black = { .alpha = 255 };
static const color white = { .red = 255, .green = 255, .blue = 255, .alpha = 255 };
static const color green = { .red = 32, .green = 200, .blue = 90, .alpha = 255 };

static void charger_draw(screen *scr, const struct charger_sample *s, uint64_t ms)
{
	static font *label;
	screen_info info;
	uint64_t w, h, x, y, border, inside, fill;
	unsigned int level = s->batteries ? s->capacity_sum / s->batteries : 0;
	char text[48];
	area box;

	if (screen_get_info(scr, &info) || info.width < 48 || info.height < 32)
		return;
	w = MIN(info.width / 2, info.height / 2);
	h = w / 2;
	x = (info.width - w) / 2;
	y = (info.height - h) / 2;
	border = MAX(1U, w / 40);
	inside = w - 2 * border;
	fill = inside * level / 100;
	screen_fill_screen(scr, black);
	box = (area){ { x, y }, { x + w, y + h } };
	screen_fill_block(scr, &box, white);
	box = (area){ { x + w, y + h / 3 }, { x + w + border * 2, y + 2 * h / 3 } };
	screen_fill_block(scr, &box, white);
	box = (area){ { x + border, y + border }, { x + w - border, y + h - border } };
	screen_fill_block(scr, &box, black);
	if (s->charging)
		fill += (inside - fill) * ((ms / 500) % 4) / 4;
	if (fill) {
		box.d.x = box.s.x + fill;
		screen_fill_block(scr, &box, green);
	}
	if (!label)
		label = font_new_by_id("thin-ascii");
	if (label) {
		const char *status = s->charging ? "Charging" :
			s->full ? "Full" : s->discharging ? "Discharging" : "Battery";
		int n;

		if (s->batteries)
			n = snprintf(text, sizeof(text), "%s %u%%", status, level);
		else
			n = snprintf(text, sizeof(text), "%s --", status);
		uint64_t width = n * label->font->width;
		point pos = { width <= info.width ? (info.width - width) / 2 : 0,
			      y + h + border };
		if (pos.y + label->font->height <= info.height)
			screen_draw_ascii_string(scr, &pos, label, text);
	}
	screen_flush(scr);
}

/* Prefer the internal panel; a disconnected output can still be in inventory. */
static uint64_t charger_output(void)
{
	static uint64_t seen, output;
	uint64_t generation = display_inventory_generation();
	display_record *records;
	size_t count, written;

	if (output && seen == generation)
		return output;
	display_inventory_snapshot(NULL, 0, &written, &count);
	if (!count || count > SIZE_MAX / sizeof(*records))
		return 0;
	records = malloc(count * sizeof(*records));
	if (!records)
		return 0;
	output = 0;
	display_inventory_snapshot(records, count, &written, &count);
	for (size_t i = 0; i < written; i++) {
		if (!records[i].connected)
			continue;
		if (!output)
			output = records[i].id;
		if (records[i].role == DISPLAY_ENDPOINT_ROLE_INTERNAL) {
			output = records[i].id;
			break;
		}
	}
	free(records);
	seen = generation;
	return output;
}

void charger_display_update(const struct charger_sample *s, bool on, uint64_t ms)
{
	static uint64_t last_id, last_generation;
	static bool last_on;
	display_record record;
	display_endpoint *endpoint;
	display_access access;
	display_device *display;
	uint64_t id = charger_output();
	bool changed;

	endpoint = display_endpoint_get_by_id(id);
	if (!endpoint)
		return;
	if (display_endpoint_record_get(endpoint, &record) || !record.connected)
		goto done;
	changed = last_id != record.id || last_generation != record.attachment || last_on != on;
	if (!on && !changed)
		goto done;
	if (!display_endpoint_access_begin(endpoint, &access)) {
		int r = 0;

		display = display_from_device(access.device);
		if (changed && on && display && display->panel_power)
			r = display->panel_power(display, true);
		if (on)
			charger_draw(access.screen, s, ms);
		else {
			screen_fill_screen(access.screen, black);
			screen_flush(access.screen);
			if (display && display->panel_power)
				r = display->panel_power(display, false);
		}
		if (!r || r == ENOTSUP) {
			last_id = record.id;
			last_generation = record.attachment;
			last_on = on;
		}
		display_endpoint_access_end(&access);
	}
done:
	display_endpoint_put(endpoint);
}
