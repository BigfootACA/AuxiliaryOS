/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#include<stddef.h>
#include<stdlib.h>

int atoi(const char*s){return (int)strtol(s,NULL,10);}
long atol(const char*s){return strtol(s,NULL,10);}
long long atoll(const char*s){return strtoll(s,NULL,10);}
