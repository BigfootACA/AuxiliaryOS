/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_LIVE_INFORMATION_H
#define AUXILIARYOS_USER_SETTINGS_LIVE_INFORMATION_H

#include"menu.h"
#include"settings-private.h"

typedef struct settings_live_information settings_live_information;

struct settings_live_information{
	settings_model model;
	settings_menu*menu;
	void(*reset)(void*user);
	void*reset_user;
	settings_menu_action back;
	void*back_user;
	unsigned page;
};

extern int settings_live_information_init(
	settings_live_information*information,settings_menu*menu,
	const settings_backend_ops*backend,void(*reset)(void*user),void*reset_user,
	settings_menu_action back,void*back_user
);
extern void settings_live_information_destroy(settings_live_information*information);
extern void settings_live_information_show_input(void*opaque);
extern void settings_live_information_show_network(void*opaque);
extern void settings_live_information_show_system(void*opaque);
extern int settings_live_information_observe(
	settings_live_information*information,const struct window_event*event
);

#endif
