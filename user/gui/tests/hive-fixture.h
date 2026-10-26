/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_GUI_TESTS_HIVE_FIXTURE_H
#define AUXILIARYOS_USER_GUI_TESTS_HIVE_FIXTURE_H

#include<stddef.h>
#include<stdint.h>

extern int gui_test_make_hive(const char*path);
extern int gui_test_prepare_bcd(const char*path);
extern int gui_test_make_bigdata_hive(const char*path);
extern int gui_test_make_wide_hive(const char*path,size_t count);

#endif
