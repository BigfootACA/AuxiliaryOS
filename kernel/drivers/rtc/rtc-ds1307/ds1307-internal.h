/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _DS1307_INTERNAL_H
#define _DS1307_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/irq.h>
#include<kernel/core/irq-thread.h>
#include<kernel/time/rtc.h>
#include<kernel/storage/eeprom.h>
#include<kernel/soc/watchdog.h>
#include<kernel/soc/clock.h>

#define DS_REG_SECS                 0x00U
#define DS_REG_MIN                  0x01U
#define DS_REG_HOUR                 0x02U
#define DS_REG_WDAY                 0x03U
#define DS_REG_MDAY                 0x04U
#define DS_REG_MONTH                0x05U
#define DS_REG_YEAR                 0x06U
#define DS_REG_CONTROL              0x07U
#define DS_BIT_CH                   BIT(7)
#define DS_BIT_12HR                 BIT(6)
#define DS_BIT_PM                   BIT(5)
#define DS1338_BIT_OSF              BIT(5)

#define DS1337_REG_CONTROL          0x0eU
#define DS1337_REG_STATUS           0x0fU
#define DS1337_REG_ALARM1           0x07U
#define DS1337_BIT_NEOSC            BIT(7)
#define DS1337_BIT_RS2              BIT(4)
#define DS1337_BIT_RS1              BIT(3)
#define DS1337_BIT_INTCN            BIT(2)
#define DS1337_BIT_A2IE             BIT(1)
#define DS1337_BIT_A1IE             BIT(0)
#define DS1337_BIT_OSF              BIT(7)
#define DS3231_BIT_EN32KHZ          BIT(3)
#define DS1337_BIT_A2F              BIT(1)
#define DS1337_BIT_A1F              BIT(0)
#define DS1337_BIT_CENTURY          BIT(7)
#define DS1339_BIT_BBSQI            BIT(5)
#define DS3231_BIT_BBSQW            BIT(6)

#define DS1340_BIT_NEOSC            BIT(7)
#define DS1340_BIT_CENTURY_ENABLE   BIT(7)
#define DS1340_BIT_CENTURY          BIT(6)
#define DS1340_REG_FLAG             0x09U
#define DS1340_BIT_OSF              BIT(7)

#define M41T0_BIT_OF                BIT(7)
#define M41TXX_REG_CONTROL          0x07U

#define MCP_REG_CONTROL             0x07U
#define MCP_REG_ALARM0              0x0aU
#define MCP_REG_ALARM0_CTRL         0x0dU
#define MCP_BIT_ST                  BIT(7)
#define MCP_BIT_OSCRUN              BIT(5)
#define MCP_BIT_VBATEN              BIT(3)
#define MCP_BIT_ALM0_EN             BIT(4)
#define MCP_BIT_ALM_IF              BIT(3)
#define MCP_ALARM_MATCH_ALL         (BIT(4)|BIT(5)|BIT(6))

#define RX8025_REG_CTRL1            0x0eU
#define RX8025_REG_CTRL2            0x0fU
#define RX8025_BIT_2412             BIT(5)
#define RX8025_BIT_PON              BIT(4)
#define RX8025_BIT_XST              BIT(5)
#define RX8025_BIT_VDET             BIT(6)

#define RX8130_REG_ALARM_MIN        0x17U
#define RX8130_REG_EXTENSION        0x1cU
#define RX8130_REG_FLAG             0x1dU
#define RX8130_REG_CONTROL0         0x1eU
#define RX8130_REG_CONTROL1         0x1fU
#define RX8130_BIT_WADA             BIT(3)
#define RX8130_BIT_VLF              BIT(1)
#define RX8130_BIT_AF               BIT(3)
#define RX8130_BIT_AIE              BIT(3)
#define RX8130_BIT_INIEN            BIT(4)
#define RX8130_BIT_CHGEN            BIT(5)

#define DS1388_REG_WDOG             0x08U
#define DS1388_REG_FLAG             0x0bU
#define DS1388_REG_CONTROL          0x0cU
#define DS1388_BIT_WF               BIT(6)
#define DS1388_BIT_OSF              BIT(7)
#define DS1388_BIT_RST              BIT(0)
#define DS1388_BIT_WDE              BIT(1)
#define DS1388_BIT_NEOSC            BIT(7)

#define DS_TRICKLE_MAGIC            0xa0U
#define DS_TRICKLE_DIODE            BIT(2)
#define DS_TRICKLE_NO_DIODE         0U
#define DS_TRICKLE_250_OHM          1U
#define DS_TRICKLE_2K_OHM           2U
#define DS_TRICKLE_4K_OHM           3U

typedef enum ds_type{
	DS_UNKNOWN,DS_1307,DS_1308,DS_1337,DS_1338,DS_1339,DS_1340,
	DS_1341,DS_1388,DS_3231,M41T0,M41T00,M41T11,MCP794XX,
	RX8025,RX8130,
}ds_type;

typedef enum ds_alarm_type{
	DS_ALARM_NONE,DS_ALARM_1337,DS_ALARM_MCP794XX,DS_ALARM_RX8130,
}ds_alarm_type;

typedef struct ds_desc{
	uint8_t offset;
	uint8_t century_reg;
	uint8_t century_enable;
	uint8_t century_bit;
	uint8_t bbsqi;
	uint8_t nvram_offset;
	uint8_t nvram_size;
	uint8_t trickle_reg;
	ds_alarm_type alarm;
	bool trickle_resistor;
	bool trickle_default;
}ds_desc;

typedef struct ds_calendar{
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;
	unsigned second;
	unsigned wday;
}ds_calendar;

typedef struct ds1307{
	i2c_client*client;
	const ds_desc*desc;
	ds_type type;
	device rtc_dev;
	rtc_ops rtc_ops;
	mutex op_lock;
	// the alarm interrupt, its pin then not a clock output; NULL with none
	irq_thread*irq_thread;
	unsigned irq;
	bool rtc_registered;
	eeprom_device eeprom;
	char eeprom_name[64];
	bool eeprom_registered;
	watchdog_device watchdog;
	char watchdog_name[64];
	bool watchdog_registered;
	clk_hw clk_hw[2];
	clk_hw*clocks[2];
	clk_provider provider;
	char clock_name[2][64];
	bool clock_registered[2];
	bool provider_registered;
}ds1307;

extern const ds_desc ds_descs[RX8130+1];
extern unsigned ds_month_days(unsigned year,unsigned month);
extern int ds_calendar_to_time(const ds_calendar*calendar,time_t*out);
extern int ds_time_to_calendar(time_t value,ds_calendar*calendar);
extern uint8_t ds_bcd(unsigned value);
extern unsigned ds_bin(uint8_t value);
extern int ds_read_block(ds1307*ds,uint8_t reg,void*buffer,size_t length);
extern int ds_write_block(ds1307*ds,uint8_t reg,const void*buffer,size_t length);
extern int ds_read_byte(ds1307*ds,uint8_t reg,uint8_t*value);
extern int ds_write_byte(ds1307*ds,uint8_t reg,uint8_t value);
extern int ds_update_bits_locked(ds1307*ds,uint8_t reg,uint8_t mask,uint8_t value);
extern int ds_read_calendar_locked(ds1307*ds,ds_calendar*calendar);
extern int ds_rtc_read_time(device*dev,timespec*time);
extern int ds_rtc_set_time(device*dev,const timespec*time);
extern int ds_read_alarm(device*dev,rtc_alarm*alarm);
extern int ds_set_alarm(device*dev,const rtc_alarm*alarm);
extern int ds_alarm_enable(device*dev,bool enable);
extern void ds_init_alarm_ops(ds1307*ds);
extern void ds_stop_irq(ds1307*ds);
extern int ds_start_irq(ds1307*ds);
extern int ds_register_eeprom(ds1307*ds);
extern int ds_register_watchdog(ds1307*ds);
extern int ds_register_clocks(ds1307*ds);
extern int ds_probe(i2c_client*client,const i2c_device_id*id);
extern int ds_remove(i2c_client*client);

#endif
