/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_PRIVATE_H
#define AUXILIARYOS_USER_SETTINGS_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/canvas.h>
#include<gui/font.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<sys/window.h>

#define SETTINGS_INTERFACE_NAME_MAX 16U
#define SETTINGS_ADDRESS_MAX 48U
#define SETTINGS_CPU_NAME_MAX 96U
#define SETTINGS_PAGE_COUNT 4U
#define SETTINGS_THEME_COUNT 3U
#define SETTINGS_DENSITY_COUNT 3U
#define SETTINGS_HIT_NONE UINT32_MAX
#define SETTINGS_HIT_PAGE_BASE 0U
#define SETTINGS_HIT_THEME_BASE 16U
#define SETTINGS_HIT_DENSITY_BASE 24U
#define SETTINGS_HIT_REFRESH 32U
#define SETTINGS_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define SETTINGS_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define SETTINGS_ACCESSIBILITY_NAVIGATION_ID UINT64_C(3)
#define SETTINGS_ACCESSIBILITY_CONTENT_ID UINT64_C(4)
#define SETTINGS_ACCESSIBILITY_TITLE_ID UINT64_C(5)
#define SETTINGS_ACCESSIBILITY_PAGE_BASE UINT64_C(100)
#define SETTINGS_ACCESSIBILITY_THEME_BASE UINT64_C(200)
#define SETTINGS_ACCESSIBILITY_DENSITY_BASE UINT64_C(300)
#define SETTINGS_ACCESSIBILITY_REFRESH_ID UINT64_C(400)
#define SETTINGS_ACCESSIBILITY_INPUT_BASE UINT64_C(0x10000)
#define SETTINGS_ACCESSIBILITY_NETWORK_BASE UINT64_C(0x20000)
#define SETTINGS_ACCESSIBILITY_SYSTEM_BASE UINT64_C(0x30000)
#define SETTINGS_ACCESSIBILITY_INITIAL_CAPACITY 32U

typedef enum settings_page settings_page;
typedef enum settings_theme_mode settings_theme_mode;
typedef struct settings_network_interface settings_network_interface;
typedef struct settings_network_info settings_network_info;
typedef struct settings_system_info settings_system_info;
typedef struct settings_input_source settings_input_source;
typedef struct settings_backend_ops settings_backend_ops;
typedef struct settings_model settings_model;
typedef struct settings_layout settings_layout;
typedef struct settings_config settings_config;
typedef struct settings_app settings_app;

enum settings_page{
	SETTINGS_PAGE_DISPLAY,
	SETTINGS_PAGE_INPUT,
	SETTINGS_PAGE_NETWORK,
	SETTINGS_PAGE_SYSTEM,
};

enum settings_theme_mode{
	SETTINGS_THEME_DARK,
	SETTINGS_THEME_LIGHT,
	SETTINGS_THEME_HIGH_CONTRAST,
};

struct settings_network_interface{
	unsigned index;
	unsigned flags;
	int mtu;
	char name[SETTINGS_INTERFACE_NAME_MAX];
	char ipv4[SETTINGS_ADDRESS_MAX];
	char netmask[SETTINGS_ADDRESS_MAX];
	uint8_t mac[6];
	bool address_valid;
	bool mac_valid;
};

struct settings_network_info{
	settings_network_interface*interfaces;
	size_t count;
	size_t capacity;
};

struct settings_system_info{
	char sysname[65];
	char nodename[65];
	char release[65];
	char version[65];
	char machine[65];
	char cpu_name[SETTINGS_CPU_NAME_MAX];
	uint64_t memory_total_kib;
	uint64_t memory_free_kib;
	uint64_t memory_available_kib;
	unsigned cpu_count;
};

struct settings_input_source{
	uint32_t kind;
	uint16_t bustype;
	uint16_t vendor;
	uint16_t product;
	uint16_t version;
	uint64_t timestamp_ms;
	uint64_t sequence;
	uint64_t events;
};

struct settings_backend_ops{
	int(*network)(void*opaque,settings_network_info*info);
	int(*system)(void*opaque,settings_system_info*info);
};

struct settings_model{
	const settings_backend_ops*backend;
	void*backend_opaque;
	settings_network_info network;
	settings_system_info system;
	settings_input_source*input_sources;
	struct window_ioctl_caps display_caps;
	struct window_ioctl_info window_info;
	gui_theme theme;
	settings_page page;
	settings_theme_mode theme_mode;
	gui_theme_density density;
	size_t input_source_count;
	size_t input_source_capacity;
	uint64_t refresh_generation;
	bool network_valid;
	bool system_valid;
	bool display_valid;
	bool focused;
	bool dirty;
};

struct settings_layout{
	gui_rect header;
	gui_rect navigation;
	gui_rect content;
	gui_rect page_buttons[SETTINGS_PAGE_COUNT];
	gui_rect theme_buttons[SETTINGS_THEME_COUNT];
	gui_rect density_buttons[SETTINGS_DENSITY_COUNT];
	gui_rect refresh_button;
	bool narrow;
};

struct settings_config{
	const settings_backend_ops*backend;
	void*backend_opaque;
	const gui_window_client_ops*window_ops;
	void*window_opaque;
	unsigned output;
	settings_theme_mode theme;
	gui_theme_density density;
};

struct settings_app{
	settings_model model;
	gui_window_client window;
	gui_canvas canvas;
	gui_accessibility_node*accessibility_nodes;
	size_t accessibility_capacity;
	gui_accessibility_tree accessibility_tree;
	settings_layout layout;
	uint64_t cookie;
	uint32_t hover_hit;
	uint32_t pressed_hit;
	uint32_t accessibility_focused_hit;
	uint32_t touch_slot;
	unsigned output;
	bool initialized;
	bool running;
	bool window_alive;
	bool touch_pressed;
};

extern const settings_backend_ops settings_posix_backend;

extern int settings_network_info_reserve(settings_network_info*info,size_t required);
extern void settings_network_info_reset(settings_network_info*info);
extern void settings_network_info_destroy(settings_network_info*info);

extern int settings_model_init(
	settings_model*model,const settings_backend_ops*backend,void*opaque,
	settings_theme_mode theme,gui_theme_density density
);
extern int settings_model_set_page(settings_model*model,settings_page page);
extern int settings_model_set_theme(settings_model*model,settings_theme_mode theme);
extern int settings_model_set_density(settings_model*model,gui_theme_density density);
extern int settings_model_refresh(settings_model*model,settings_page page);
extern int settings_model_set_display(
	settings_model*model,const struct window_ioctl_caps*caps,
	const struct window_ioctl_info*info
);
extern int settings_model_observe_input(
	settings_model*model,const struct window_event*event
);
extern int settings_model_reserve_input(settings_model*model,size_t required);
extern void settings_model_destroy(settings_model*model);
extern const char*settings_input_kind_name(uint32_t kind);

extern int settings_layout_compute(
	settings_layout*layout,uint32_t width,uint32_t height,
	const gui_theme*theme
);
extern uint32_t settings_layout_hit(
	const settings_layout*layout,gui_point point
);
extern int settings_activate_hit(settings_app*app,uint32_t hit);
extern int settings_accessibility_build(settings_app*app);
extern int settings_accessibility_publish(settings_app*app);
extern int settings_accessibility_handle_event(
	settings_app*app,const struct window_event*event
);
extern int settings_render(
	settings_app*app
);
extern int settings_handle_event(
	settings_app*app,const struct window_event*event
);

extern int settings_app_init(settings_app*app,const settings_config*config);
extern int settings_app_open(settings_app*app);
extern int settings_app_reconfigure(settings_app*app);
extern int settings_app_step(settings_app*app,int timeout_ms);
extern int settings_app_destroy(settings_app*app);

#endif
