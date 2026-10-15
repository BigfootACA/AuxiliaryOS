// SPDX-License-Identifier: GPL-2.0-only
/* Register programming adapted from Linux phy-dioo-dio36600.c. */
#define TAG "dio36600"
#include "dio36600.h"
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>

#define DIO36600_REG_EUSB2_RX_CTRL		0x04
#define  DIO36600_EUSB2_RX_SQUELCH		0x30U
#define  DIO36600_EUSB2_RX_EQ			0x7U

#define DIO36600_REG_EUSB2_TX_CTRL		0x05
#define  DIO36600_EUSB2_TX_SWING		0x30U
#define  DIO36600_EUSB2_TX_DE_EMPH		0x3U

#define DIO36600_REG_USB2_RX_CTRL		0x06
#define  DIO36600_USB2_RX_SQUELCH		0x70U
#define  DIO36600_USB2_RX_EQ			0x7U

#define DIO36600_REG_USB2_TX_CTRL1		0x07
#define  DIO36600_USB2_TX_DE_EMPH_WIDTH		0x30U
#define  DIO36600_USB2_TX_DE_EMPH		0x7U

#define DIO36600_REG_USB2_TX_CTRL2		0x08
#define  DIO36600_USB2_FS_EDGE			BIT(6)
#define  DIO36600_USB2_HS_EDGE			0x30U
#define  DIO36600_USB2_TX_SWING			0x7U

#define DIO36600_REG_USB2_HS_TERM		0x09
#define  DIO36600_USB2_HS_TERM			0x7U

#define DIO36600_REG_USB2_HS_DISC		0x0a
#define  DIO36600_USB2_HS_DISC			0x3U


#define DIO36600_RSVD UINT32_MAX

struct dio36600_tune {
	const char *prop;
	uint8_t reg;
	uint8_t mask;
	uint8_t num_values;
	uint32_t values[8];
};

static const struct dio36600_tune dio36600_tunes[] = {
	{
		.prop = "dioo,eusb2-rx-squelch-threshold-microvolt",
		.reg = DIO36600_REG_EUSB2_RX_CTRL,
		.mask = DIO36600_EUSB2_RX_SQUELCH,
		.values = { 50000, 65000, 85000, 95000 },
		.num_values = 4,
	}, {
		.prop = "dioo,eusb2-rx-equalization-db",
		.reg = DIO36600_REG_EUSB2_RX_CTRL,
		.mask = DIO36600_EUSB2_RX_EQ,
		.values = { 0, 1, 2, 3, 4 },
		.num_values = 5,
	}, {
		.prop = "dioo,eusb2-tx-swing-microvolt",
		.reg = DIO36600_REG_EUSB2_TX_CTRL,
		.mask = DIO36600_EUSB2_TX_SWING,
		.values = { 180000, 200000, 220000, 240000 },
		.num_values = 4,
	}, {
		.prop = "dioo,eusb2-tx-de-emphasis-db",
		.reg = DIO36600_REG_EUSB2_TX_CTRL,
		.mask = DIO36600_EUSB2_TX_DE_EMPH,
		.values = { 0, 1, 2, 3 },
		.num_values = 4,
	}, {
		.prop = "dioo,usb2-rx-squelch-threshold-microvolt",
		.reg = DIO36600_REG_USB2_RX_CTRL,
		.mask = DIO36600_USB2_RX_SQUELCH,
		.values = { DIO36600_RSVD, 65000, 85000, 95000,
			    110000, 125000, 140000, 155000 },
		.num_values = 8,
	}, {
		.prop = "dioo,usb2-rx-equalization-db",
		.reg = DIO36600_REG_USB2_RX_CTRL,
		.mask = DIO36600_USB2_RX_EQ,
		.values = { 0, 1, 2, 3, 4 },
		.num_values = 5,
	}, {
		.prop = "dioo,usb2-tx-de-emphasis-width-percent",
		.reg = DIO36600_REG_USB2_TX_CTRL1,
		.mask = DIO36600_USB2_TX_DE_EMPH_WIDTH,
		.values = { 0, 50, 80 },
		.num_values = 3,
	}, {
		.prop = "dioo,usb2-tx-de-emphasis-db",
		.reg = DIO36600_REG_USB2_TX_CTRL1,
		.mask = DIO36600_USB2_TX_DE_EMPH,
		.values = { 0, 1, 2, 3, 4, 5, 6 },
		.num_values = 7,
	}, {
		.prop = "dioo,usb2-fs-rise-fall-time-ns",
		.reg = DIO36600_REG_USB2_TX_CTRL2,
		.mask = DIO36600_USB2_FS_EDGE,
		.values = { 20, 14 },
		.num_values = 2,
	}, {
		.prop = "dioo,usb2-hs-rise-fall-time-ps",
		.reg = DIO36600_REG_USB2_TX_CTRL2,
		.mask = DIO36600_USB2_HS_EDGE,
		.values = { 900, 830, 760 },
		.num_values = 3,
	}, {
		.prop = "dioo,usb2-tx-swing-microvolt",
		.reg = DIO36600_REG_USB2_TX_CTRL2,
		.mask = DIO36600_USB2_TX_SWING,
		.values = { 350000, 400000, 450000, 500000,
			    550000, 600000, 650000, 700000 },
		.num_values = 8,
	}, {
		.prop = "dioo,usb2-hs-termination-ohms",
		.reg = DIO36600_REG_USB2_HS_TERM,
		.mask = DIO36600_USB2_HS_TERM,
		.values = { 100, 95, 90, 85, 80 },
		.num_values = 5,
	}, {
		.prop = "dioo,usb2-hs-disconnect-threshold-microvolt",
		.reg = DIO36600_REG_USB2_HS_DISC,
		.mask = DIO36600_USB2_HS_DISC,
		.values = { 575000, 675000, 775000, 875000 },
		.num_values = 4,
	},
};


int dio36600_validate_id(struct dio36600 *dio)
{
	uint8_t id[4];
	int r = regmap_bulk_read(dio->map, DIO36600_REG_REVISION_ID, id, sizeof(id));

	if (r)
		return r;
	return ((uint16_t)id[2] << 8 | id[1]) == DIO36600_CHIP_ID ? 0 : ENODEV;
}

int dio36600_configure(struct dio36600 *dio)
{
	int r;

	/* The reset write is accepted without acknowledging its final byte. */
	r = regmap_write(dio->map, DIO36600_REG_RESET_CTRL, DIO36600_SOFT_RESET);
	if (r && r != EIO)
		return r;
	usleep(DIO36600_STARTUP_US);
	r = dio36600_validate_id(dio);
	if (r)
		return r;
	for (unsigned int reg = 0; reg < ARRAY_SIZE(dio->tune_mask); reg++) {
		if (!dio->tune_mask[reg])
			continue;
		r = regmap_update_bits(dio->map, reg, dio->tune_mask[reg], dio->tune_val[reg]);
		if (r)
			return r;
	}
	return 0;
}

int dio36600_parse_tuning(struct dio36600 *dio)
{
	fdt tree = of_node_get_fdt(&dio->dev->of);
	uint32_t value;
	int length;

	memset(dio->tune_mask, 0, sizeof(dio->tune_mask));
	memset(dio->tune_val, 0, sizeof(dio->tune_val));
	if (!tree)
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(dio36600_tunes); i++) {
		const struct dio36600_tune *tune = &dio36600_tunes[i];
		const fdt32_t *property = fdt_getprop(tree, dio->dev->of.node,
						   tune->prop, &length);
		unsigned int code;

		if (!property) {
			if (length == -FDT_ERR_NOTFOUND)
				continue;
			return EINVAL;
		}
		if (length != sizeof(*property))
			return EINVAL;
		value = fdt32_to_cpu(*property);
		for (code = 0; code < tune->num_values; code++)
			if (tune->values[code] != DIO36600_RSVD && tune->values[code] == value)
				break;
		if (code == tune->num_values)
			return EINVAL;
		dio->tune_mask[tune->reg] |= tune->mask;
		dio->tune_val[tune->reg] |= code << __builtin_ctz(tune->mask);
	}
	if (fdt_getprop(tree, dio->dev->of.node, "dioo,auto-resume", &length)) {
		dio->tune_mask[DIO36600_REG_LINK_CTRL2] |= DIO36600_AUTO_RESUME_EN;
		dio->tune_val[DIO36600_REG_LINK_CTRL2] |= DIO36600_AUTO_RESUME_EN;
	}
	return 0;
}
