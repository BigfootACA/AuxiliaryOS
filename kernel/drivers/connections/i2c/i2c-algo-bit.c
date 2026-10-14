// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Bit algorithm adapted from Linux i2c-algo-bit.c.
 * Copyright (C) 1995-2000 Simon G. Vogl
 * Contributions by Frodo Looijaard, Kyosti Malkki and Jean Delvare.
 */

#include <errno.h>
#include <kernel/connections/i2c-algo-bit.h>
#include <kernel/core/kernel.h>
#include <kernel/time/timer.h>

static int bit_sdalo(struct i2c_algo_bit_data *bit)
{
	int r = bit->setsda(bit->data, false);

	if (!r)
		usleep(bit->udelay / 2U + bit->udelay % 2U);
	return r;
}

static int bit_sdahi(struct i2c_algo_bit_data *bit)
{
	int r = bit->setsda(bit->data, true);

	if (!r)
		usleep(bit->udelay / 2U + bit->udelay % 2U);
	return r;
}

static int bit_scllo(struct i2c_algo_bit_data *bit)
{
	int r = bit->setscl(bit->data, false);

	if (!r)
		usleep(bit->udelay / 2U);
	return r;
}

static int bit_sclhi(struct i2c_algo_bit_data *bit)
{
	uint64_t started = 0, polls = 0;
	uint64_t budget = (uint64_t)bit->timeout_ms * 1000U;
	bool timed = timer_is_initialized(), high;
	int r;

	r = bit->setscl(bit->data, true);
	if (r)
		return r;
	if (!bit->getscl)
		goto done;
	if (timed)
		started = timer_read_milliseconds();
	for (;;) {
		r = bit->getscl(bit->data, &high);
		if (r)
			return r;
		if (high)
			break;
		if (polls >= budget ||
		    (timed && timer_read_milliseconds() - started >=
		     bit->timeout_ms)) {
			r = bit->getscl(bit->data, &high);
			if (r)
				return r;
			if (!high)
				return ETIMEDOUT;
			break;
		}
		usleep(1);
		polls++;
	}

done:
	usleep(bit->udelay);
	return 0;
}

static int bit_release(struct i2c_algo_bit_data *bit)
{
	int sda = bit->setsda(bit->data, true);
	int scl = bit->setscl(bit->data, true);

	return sda ? sda : scl;
}

static int bit_start(struct i2c_algo_bit_data *bit, bool *started)
{
	bool high;
	int r;

	*started = false;
	r = bit_sdahi(bit);
	if (r)
		return r;
	r = bit_sclhi(bit);
	if (r)
		return r;
	r = bit->getsda(bit->data, &high);
	if (r)
		return r;
	if (!high)
		return EBUSY;
	r = bit->setsda(bit->data, false);
	if (r)
		return r;
	*started = true;
	usleep(bit->udelay);
	return bit_scllo(bit);
}

static int bit_repstart(struct i2c_algo_bit_data *bit)
{
	int r;

	r = bit_sdahi(bit);
	if (r)
		return r;
	r = bit_sclhi(bit);
	if (r)
		return r;
	r = bit->setsda(bit->data, false);
	if (r)
		return r;
	usleep(bit->udelay);
	return bit_scllo(bit);
}

static int bit_stop(struct i2c_algo_bit_data *bit)
{
	bool high;
	int r, release;

	r = bit_sdalo(bit);
	if (!r)
		r = bit_sclhi(bit);
	release = bit->setsda(bit->data, true);
	usleep(bit->udelay);
	if (r || release) {
		(void)bit_release(bit);
		return r ? r : release;
	}
	r = bit->getsda(bit->data, &high);
	return r ? r : (high ? 0 : EBUSY);
}

static int bit_outb(struct i2c_algo_bit_data *bit, uint8_t byte, bool *ack)
{
	bool high;
	int r;

	for (int shift = 7; shift >= 0; shift--) {
		r = bit->setsda(bit->data, !!(byte & (1U << shift)));
		if (r)
			return r;
		usleep(bit->udelay / 2U + bit->udelay % 2U);
		r = bit_sclhi(bit);
		if (r)
			return r;
		r = bit_scllo(bit);
		if (r)
			return r;
	}
	r = bit_sdahi(bit);
	if (r)
		return r;
	r = bit_sclhi(bit);
	if (r)
		return r;
	r = bit->getsda(bit->data, &high);
	if (r)
		return r;
	*ack = !high;
	return bit_scllo(bit);
}

static int bit_address_byte(struct i2c_algo_bit_data *bit, uint8_t byte)
{
	bool ack;
	int r = bit_outb(bit, byte, &ack);

	return r ? r : (ack ? 0 : ENXIO);
}

static int bit_address(struct i2c_algo_bit_data *bit, const i2c_msg *msg)
{
	uint8_t address;
	int r;

	if (!(msg->flags & I2C_M_TEN))
		return bit_address_byte(bit, (msg->addr << 1) |
					 !!(msg->flags & I2C_M_RD));
	address = 0xf0U | ((msg->addr >> 7) & 6U);
	r = bit_address_byte(bit, address);
	if (r)
		return r;
	r = bit_address_byte(bit, msg->addr & 0xffU);
	if (r || !(msg->flags & I2C_M_RD))
		return r;
	r = bit_repstart(bit);
	if (r)
		return r;
	return bit_address_byte(bit, address | 1U);
}

static int bit_inb(struct i2c_algo_bit_data *bit, uint8_t *byte)
{
	uint8_t value = 0;
	bool high;
	int r;

	r = bit_sdahi(bit);
	if (r)
		return r;
	for (unsigned int i = 0; i < 8; i++) {
		r = bit_sclhi(bit);
		if (r)
			return r;
		r = bit->getsda(bit->data, &high);
		if (r)
			return r;
		value = (value << 1) | high;
		r = bit->setscl(bit->data, false);
		if (r)
			return r;
		usleep(i == 7 ? bit->udelay / 2U : bit->udelay);
	}
	*byte = value;
	return 0;
}

static int bit_acknak(struct i2c_algo_bit_data *bit, bool ack)
{
	int r = bit->setsda(bit->data, !ack);

	if (r)
		return r;
	usleep(bit->udelay / 2U + bit->udelay % 2U);
	r = bit_sclhi(bit);
	if (r)
		return r;
	return bit_scllo(bit);
}

static int bit_xfer(i2c_adapter *adapter, i2c_msg *msgs, int num, int *done)
{
	const uint16_t flags = I2C_M_RD | I2C_M_TEN | I2C_M_DMA_SAFE;
	struct i2c_algo_bit_data *bit;
	bool started;
	int r, cleanup;

	if (!done)
		return EINVAL;
	*done = 0;
	if (!adapter || !adapter->algo_data || !msgs || num <= 0)
		return EINVAL;
	bit = adapter->algo_data;
	if (!bit->setsda || !bit->setscl || !bit->getsda || !bit->udelay ||
	    (bit->getscl && !bit->timeout_ms))
		return EINVAL;
	for (int i = 0; i < num; i++) {
		if (msgs[i].flags & ~flags)
			return ENOTSUP;
		if (msgs[i].addr > (msgs[i].flags & I2C_M_TEN ? 0x3ffU : 0x7fU) ||
		    (msgs[i].len && !msgs[i].buf))
			return EINVAL;
	}
	bit->cleanup_error = 0;
	r = bit_start(bit, &started);
	if (r) {
		bit->cleanup_error = started ? bit_stop(bit) : bit_release(bit);
		return r;
	}
	for (int i = 0; i < num; i++) {
		if (i) {
			r = bit_repstart(bit);
			if (r)
				goto stop;
		}
		r = bit_address(bit, &msgs[i]);
		if (r)
			goto stop;
		for (unsigned int byte = 0; byte < msgs[i].len; byte++) {
			if (msgs[i].flags & I2C_M_RD) {
				r = bit_inb(bit, &msgs[i].buf[byte]);
				if (!r)
					r = bit_acknak(bit, byte + 1U < msgs[i].len);
			} else {
				bool ack;

				r = bit_outb(bit, msgs[i].buf[byte], &ack);
				if (!r && !ack)
					r = EIO;
			}
			if (r)
				goto stop;
		}
	}
stop:
	cleanup = bit_stop(bit);
	bit->cleanup_error = cleanup;
	if (!r)
		r = cleanup;
	if (!r)
		*done = num;
	return r;
}

static uint32_t bit_functionality(i2c_adapter *adapter)
{
	(void)adapter;
	return I2C_FUNC_I2C | I2C_FUNC_10BIT_ADDR | I2C_FUNC_SMBUS_EMUL;
}

const i2c_algorithm i2c_bit_algo = {
	.master_xfer = bit_xfer,
	.functionality = bit_functionality,
};

int i2c_bit_add_bus(i2c_adapter *adapter)
{
	struct i2c_algo_bit_data *bit;

	if (!adapter || !adapter->algo_data)
		return EINVAL;
	if (adapter->registered)
		return EALREADY;
	bit = adapter->algo_data;
	if (!bit->setsda || !bit->setscl || !bit->getsda || !bit->udelay ||
	    (bit->getscl && !bit->timeout_ms))
		return EINVAL;
	adapter->algo = &i2c_bit_algo;
	return i2c_add_adapter(adapter);
}
