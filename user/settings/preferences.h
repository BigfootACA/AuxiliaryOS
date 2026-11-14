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
#define SETTINGS_PIN_MIN_LENGTH 4U
#define SETTINGS_PIN_MAX_LENGTH 15U
#define SETTINGS_CUTOUT_TEXT_MAX 12U
#define SETTINGS_CUTOUT_SIZE_MAX 100000U

typedef struct settings_preferences_ops settings_preferences_ops;
typedef struct settings_idle_lock_option settings_idle_lock_option;
typedef struct settings_pin_entry settings_pin_entry;
typedef struct settings_cutout_entry settings_cutout_entry;

typedef enum settings_pin_stage{
	SETTINGS_PIN_STAGE_IDLE,
	SETTINGS_PIN_STAGE_ENTER,
	SETTINGS_PIN_STAGE_CONFIRM,
}settings_pin_stage;

typedef enum settings_pin_feedback{
	SETTINGS_PIN_FEEDBACK_NONE,
	SETTINGS_PIN_FEEDBACK_TOO_SHORT,
	SETTINGS_PIN_FEEDBACK_MISMATCH,
}settings_pin_feedback;

enum settings_pin_submit_result{
	SETTINGS_PIN_SUBMIT_REJECTED,
	SETTINGS_PIN_SUBMIT_CONFIRM,
	SETTINGS_PIN_SUBMIT_COMPLETE,
};

typedef enum settings_cutout_stage{
	SETTINGS_CUTOUT_STAGE_IDLE,
	SETTINGS_CUTOUT_STAGE_X,
	SETTINGS_CUTOUT_STAGE_Y,
	SETTINGS_CUTOUT_STAGE_WIDTH,
	SETTINGS_CUTOUT_STAGE_HEIGHT,
}settings_cutout_stage;

typedef enum settings_cutout_feedback{
	SETTINGS_CUTOUT_FEEDBACK_NONE,
	SETTINGS_CUTOUT_FEEDBACK_REQUIRED,
	SETTINGS_CUTOUT_FEEDBACK_RANGE,
}settings_cutout_feedback;

enum settings_cutout_submit_result{
	SETTINGS_CUTOUT_SUBMIT_REJECTED,
	SETTINGS_CUTOUT_SUBMIT_NEXT,
	SETTINGS_CUTOUT_SUBMIT_COMPLETE,
};

struct settings_pin_entry{
	settings_pin_stage stage;
	settings_pin_feedback feedback;
	char first[SETTINGS_PIN_MAX_LENGTH+1U];
	char input[SETTINGS_PIN_MAX_LENGTH+1U];
};

struct settings_cutout_entry{
	settings_cutout_stage stage;
	settings_cutout_feedback feedback;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	char input[SETTINGS_CUTOUT_TEXT_MAX];
	bool replace_input;
};

struct settings_idle_lock_option{
	uint32_t seconds;
	const char*label;
};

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
extern uint32_t settings_preferences_step_brightness(uint32_t value,bool increase);
extern uint32_t settings_preferences_step_pointer_speed(uint32_t value,bool increase);
extern size_t settings_preferences_idle_lock_option_count(void);
extern const settings_idle_lock_option*settings_preferences_idle_lock_option_at(
	size_t index
);
extern const settings_idle_lock_option*settings_preferences_idle_lock_option_for_seconds(
	uint32_t seconds
);
extern int settings_preferences_set_pin(shell_prefs*prefs,const char*pin);
extern void settings_pin_entry_begin(settings_pin_entry*entry);
extern void settings_pin_entry_cancel(settings_pin_entry*entry);
extern bool settings_pin_entry_active(const settings_pin_entry*entry);
extern bool settings_pin_entry_wants_ime(
	const settings_pin_entry*entry,bool focused,bool window_alive
);
extern int settings_pin_entry_digit(settings_pin_entry*entry,unsigned digit);
extern int settings_pin_entry_backspace(settings_pin_entry*entry);
extern int settings_pin_entry_submit(
	settings_pin_entry*entry,char*confirmed_pin,size_t confirmed_size
);
extern void settings_cutout_entry_begin(
	settings_cutout_entry*entry,const shell_prefs*prefs
);
extern void settings_cutout_entry_cancel(settings_cutout_entry*entry);
extern bool settings_cutout_entry_active(const settings_cutout_entry*entry);
extern bool settings_cutout_entry_wants_ime(
	const settings_cutout_entry*entry,bool focused,bool window_alive
);
extern bool settings_cutout_entry_signed(const settings_cutout_entry*entry);
extern int settings_cutout_entry_digit(settings_cutout_entry*entry,unsigned digit);
extern int settings_cutout_entry_toggle_sign(settings_cutout_entry*entry);
extern int settings_cutout_entry_backspace(settings_cutout_entry*entry);
extern int settings_cutout_entry_submit(
	settings_cutout_entry*entry,shell_prefs*prefs
);

#endif
