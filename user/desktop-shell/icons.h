/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_DESKTOP_SHELL_ICONS_H
#define AUXILIARYOS_DESKTOP_SHELL_ICONS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_image_dsc_t *shell_icon_for_program(const char *program);
extern const lv_image_dsc_t *shell_search_hint_image(void);

#ifdef __cplusplus
}
#endif

#endif
