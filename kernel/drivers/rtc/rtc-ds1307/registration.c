/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rtc-ds1307"
#include"ds1307-internal.h"

#define DS_ID(_name,_type) {_name,_type}
static const i2c_device_id ds_ids[]={
	DS_ID("ds1307",DS_1307),
	DS_ID("ds1308",DS_1308),
	DS_ID("ds1337",DS_1337),
	DS_ID("ds1338",DS_1338),
	DS_ID("ds1339",DS_1339),
	DS_ID("ds1388",DS_1388),
	DS_ID("ds1340",DS_1340),
	DS_ID("ds1341",DS_1341),
	DS_ID("ds3231",DS_3231),
	DS_ID("m41t0",M41T0),
	DS_ID("m41t00",M41T00),
	DS_ID("m41t11",M41T11),
	DS_ID("mcp7940x",MCP794XX),
	DS_ID("mcp7941x",MCP794XX),
	DS_ID("pt7c4338",DS_1307),
	DS_ID("rx8025",RX8025),
	DS_ID("isl12057",DS_1337),
	DS_ID("rx8130",RX8130),
	{{0},0},
};

#define DS_MATCH(_compatible,_type) {_compatible,(void*)(uintptr_t)(_type)}
static const of_match ds_matches[]={
	DS_MATCH("dallas,ds1307",DS_1307),
	DS_MATCH("dallas,ds1308",DS_1308),
	DS_MATCH("dallas,ds1337",DS_1337),
	DS_MATCH("dallas,ds1338",DS_1338),
	DS_MATCH("dallas,ds1339",DS_1339),
	DS_MATCH("dallas,ds1388",DS_1388),
	DS_MATCH("dallas,ds1340",DS_1340),
	DS_MATCH("dallas,ds1341",DS_1341),
	DS_MATCH("maxim,ds3231",DS_3231),
	DS_MATCH("st,m41t0",M41T0),
	DS_MATCH("st,m41t00",M41T00),
	DS_MATCH("st,m41t11",M41T11),
	DS_MATCH("microchip,mcp7940x",MCP794XX),
	DS_MATCH("microchip,mcp7941x",MCP794XX),
	DS_MATCH("pericom,pt7c4338",DS_1307),
	DS_MATCH("epson,rx8025",RX8025),
	DS_MATCH("isil,isl12057",DS_1337),
	DS_MATCH("epson,rx8130",RX8130),
	{NULL,NULL},
};

static i2c_driver ds_driver={
	.name="rtc-ds1307",
	.id_table=ds_ids,
	.of_match_table=ds_matches,
	.probe=ds_probe,
	.remove=ds_remove,
};

static void ds_driver_init(void){
	int r=i2c_register_driver(&ds_driver);
	if(r&&r!=EEXIST)log_warn("DS1307 RTC driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(ds_driver_init);
