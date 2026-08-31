/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_SETTINGS_PREFERENCES_H
#define AUXILIARYOS_USER_SETTINGS_PREFERENCES_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/shell-prefs.h>

#define SETTINGS_PREFERENCES_DPI_MIN 72U
#define SETTINGS_PREFERENCES_DPI_MAX 480U
#define SETTINGS_PREFERENCES_DPI_STEP 10U

typedef struct settings_preferences_ops settings_preferences_ops;

struct settings_preferences_ops{
	int(*save)(void*opaque,const shell_prefs*prefs);
	int(*notify)(void*opaque);
};

extern int settings_preferences_wm_socket(
	unsigned output,const char*override_path,char*path,size_t path_size
);
extern int settings_preferences_commit(
	shell_prefs*current,const shell_prefs*previous,
	const settings_preferences_ops*ops,void*opaque,
	char*status,size_t status_size
);
extern uint32_t settings_preferences_step_dpi(uint32_t dpi,bool increase);

#endif
