/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_HELP_H
#define TOOLBOX_HELP_H

#include"toolbox.h"

typedef struct toolbox_help{
	const char*name;
	const char*usage;
	const char*summary;
	const char*options;
	const char*notes;
}toolbox_help;

extern const toolbox_help toolbox_help_a[];
extern const toolbox_help toolbox_help_b[];
extern const toolbox_help toolbox_help_c[];
extern const toolbox_help toolbox_help_d[];
extern const toolbox_help toolbox_help_e[];
extern const toolbox_help toolbox_help_f[];
extern const toolbox_help toolbox_help_g[];

#endif
