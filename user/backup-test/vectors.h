/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _BACKUP_TEST_VECTORS_H
#define _BACKUP_TEST_VECTORS_H

/* Fixed AUXBACK1 archives, written by utils/gen-backup-vectors.py. */
#define EMPTY_SETTINGS_VECTOR_SIZE 180
#define APP_VECTOR_SIZE 396

#ifndef _ASM_FILE
#include<stdint.h>

extern const uint8_t empty_settings_vector[EMPTY_SETTINGS_VECTOR_SIZE];
extern const uint8_t app_vector[APP_VECTOR_SIZE];
#endif
#endif
