/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_GUI_LIVE_WALLPAPER_CLIENT_H
#define AUXILIARYOS_GUI_LIVE_WALLPAPER_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct live_wallpaper_client {
	int bus;
	int channel;
	char channel_name[64];
	uint64_t sequence;
	unsigned timeouts;
	bool available;
} live_wallpaper_client;

extern int live_wallpaper_client_open(live_wallpaper_client *client);
extern void live_wallpaper_client_close(live_wallpaper_client *client);
extern int live_wallpaper_client_render(
	live_wallpaper_client *client, uint32_t width, uint32_t height,
	uint64_t frame, void *pixels, size_t capacity, size_t *bytes
);

#endif
