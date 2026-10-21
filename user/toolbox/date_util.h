/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_DATE_UTIL_H
#define TOOLBOX_DATE_UTIL_H

int date_parse_time(
	const char*text,const char*format,const timespec*now,bool utc,timespec*result
);
int date_format_time(
	char*out,size_t size,const char*format,const timespec*time,bool utc
);

#endif
