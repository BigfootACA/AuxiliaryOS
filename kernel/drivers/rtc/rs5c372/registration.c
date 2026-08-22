/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rtc-rs5c372"
#include"rs5c372-internal.h"
#include<errno.h>
#include<string.h>

#define RS5C_ID(_name,_type) {_name,_type}
static const i2c_device_id rs5c372_ids[]={
	RS5C_ID("r2025sd",RS5C_R2025SD),
	RS5C_ID("r2221tl",RS5C_R2221TL),
	RS5C_ID("rs5c372a",RS5C_RS5C372A),
	RS5C_ID("rs5c372b",RS5C_RS5C372B),
	RS5C_ID("rv5c386",RS5C_RV5C386),
	RS5C_ID("rv5c387a",RS5C_RV5C387A),
	{{0},0},
};

#define RS5C_MATCH(_name,_type) {_name,(void*)(uintptr_t)(_type)}
static const of_match rs5c372_matches[]={
	RS5C_MATCH("ricoh,r2025sd",RS5C_R2025SD),
	RS5C_MATCH("ricoh,r2221tl",RS5C_R2221TL),
	RS5C_MATCH("ricoh,rs5c372a",RS5C_RS5C372A),
	RS5C_MATCH("ricoh,rs5c372b",RS5C_RS5C372B),
	RS5C_MATCH("ricoh,rv5c386",RS5C_RV5C386),
	RS5C_MATCH("ricoh,rv5c387a",RS5C_RV5C387A),
	{NULL,NULL},
};

static i2c_driver rs5c372_driver={
	.name="rtc-rs5c372",
	.id_table=rs5c372_ids,
	.of_match_table=rs5c372_matches,
	.probe=rs5c372_probe,
	.remove=rs5c372_remove,
};

static void rs5c372_driver_init(void){
	int r=i2c_register_driver(&rs5c372_driver);
	if(r&&r!=EEXIST)log_warn("RS5C372 RTC driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(rs5c372_driver_init);
