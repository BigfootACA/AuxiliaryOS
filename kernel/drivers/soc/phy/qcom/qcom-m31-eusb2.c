/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm M31 eUSB2 PHY, adapted from Linux mainline. */

#define TAG "qcom-m31-eusb2"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>

#define M31_UTMI_CTRL0                 0x03cU
#define M31_UTMI_SLEEP                 BIT(0)
#define M31_UTMI_CTRL5                 0x050U
#define M31_UTMI_POR                   BIT(1)
#define M31_HS_PHY_CTRL_COMMON0        0x054U
#define M31_PHY_ENABLE                 BIT(0)
#define M31_SIDDQ_SEL                  BIT(1)
#define M31_SIDDQ                      BIT(2)
#define M31_FSEL_MASK                  (0x7U<<4)
#define M31_HS_PHY_CTRL2               0x064U
#define M31_SUSPEND_N                  BIT(2)
#define M31_SUSPEND_N_SEL              BIT(3)
#define M31_CFG0                       0x094U
#define M31_UTMI_OVERRIDE              BIT(1)
#define M31_FSEL_SEL                   0x0b8U
#define M31_FSEL_SELECT                BIT(0)
#define M31_CFG1                       0x154U
#define M31_PLL_ENABLE                 BIT(0)
#define M31_XCFGI_7_0                  0x15cU
#define M31_PLL_LOCK_TIME              0x3U
#define M31_XCFGI_31_24                0x168U
#define M31_HSTX_SLEW                  0x7U
#define M31_XCFGI_39_32                0x16cU
#define M31_HSTX_PREEMPHASIS           (0x3U<<2)
#define M31_XCFGI_71_64                0x17cU
#define M31_HSTX_SWING                 0xfU
#define M31_XCFGI_159_152 0x1a8U
#define M31_SE0_TIMEOUT BIT(7)
#define M31_LAST_REGISTER M31_XCFGI_159_152

typedef struct qcom_m31_entry{
	uint16_t offset;
	uint32_t mask;
	uint32_t value;
}qcom_m31_entry;

typedef struct qcom_m31_data{
	const qcom_m31_entry*setup;
	unsigned setup_count;
	const qcom_m31_entry*override;
	unsigned override_count;
	const qcom_m31_entry*reset;
	unsigned reset_count;
	unsigned fsel;
	unsigned int supply_count;
	const char *supply_names[3];
	bool legacy;
}qcom_m31_data;

typedef struct qcom_m31_eusb2{
	device*dev;
	uint8_t*base;
	size_t length;
	const qcom_m31_data*data;
	clk*ref_clk;
	reset_control*reset;
	struct regulator *vregs[3];
	clk *ref_clk_src;
	device_mem *eud_enable;
	device_mem *eud_detect;
	qcom_m31_entry *param_override;
	unsigned int param_override_count;
	unsigned int loaded_vregs;
	int voltage_min;
	int voltage_max;
	bool source_clock_enabled;
	bool eud_detect_owned;
	phy*repeater;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	unsigned enabled_vregs;
	bool initialized;
	bool repeater_initialized;
	bool clock_enabled;
	bool reset_assert_needed;
}qcom_m31_eusb2;


static const qcom_m31_entry qcom_m31_setup[]={
	{M31_CFG0,M31_UTMI_OVERRIDE,1},
	{M31_UTMI_CTRL5,M31_UTMI_POR,1},
	{M31_HS_PHY_CTRL_COMMON0,M31_PHY_ENABLE,1},
	{M31_CFG1,M31_PLL_ENABLE,0},
	{M31_FSEL_SEL,M31_FSEL_SELECT,1},
};

static const qcom_m31_entry qcom_m31_override[]={
	{M31_XCFGI_39_32,M31_HSTX_PREEMPHASIS,0},
	{M31_XCFGI_71_64,M31_HSTX_SWING,7},
	{M31_XCFGI_31_24,M31_HSTX_SLEW,0},
	{M31_XCFGI_7_0,M31_PLL_LOCK_TIME,0},
};

static const qcom_m31_entry qcom_m31_reset_sequence[]={
	{M31_HS_PHY_CTRL2,M31_SUSPEND_N_SEL,1},
	{M31_HS_PHY_CTRL2,M31_SUSPEND_N,1},
	{M31_UTMI_CTRL0,M31_UTMI_SLEEP,1},
	{M31_HS_PHY_CTRL_COMMON0,M31_SIDDQ_SEL,1},
	{M31_HS_PHY_CTRL_COMMON0,M31_SIDDQ,0},
	{M31_UTMI_CTRL5,M31_UTMI_POR,0},
	{M31_HS_PHY_CTRL2,M31_SUSPEND_N_SEL,0},
	{M31_CFG0,M31_UTMI_OVERRIDE,0},
};

static const qcom_m31_data qcom_m31_v1 = {
	.setup = qcom_m31_setup,
	.setup_count = ARRAY_SIZE(qcom_m31_setup),
	.override = qcom_m31_override,
	.override_count = ARRAY_SIZE(qcom_m31_override),
	.reset = qcom_m31_reset_sequence,
	.reset_count = ARRAY_SIZE(qcom_m31_reset_sequence),
	.fsel = 6,
	.supply_count = 2,
	.supply_names = {"vdd", "vdda12"},
};

static const qcom_m31_entry qcom_m31_legacy_setup[] = {
	{M31_CFG0, M31_UTMI_OVERRIDE, 1},
	{M31_UTMI_CTRL5, M31_UTMI_POR, 1},
	{M31_FSEL_SEL, M31_FSEL_SELECT, 1},
};

static const qcom_m31_entry qcom_m31_legacy_override[] = {
	{M31_XCFGI_159_152, M31_SE0_TIMEOUT, 1}, {M31_XCFGI_39_32, M31_HSTX_PREEMPHASIS, 0},
	{M31_XCFGI_71_64, M31_HSTX_SWING, 7},	 {M31_XCFGI_31_24, M31_HSTX_SLEW, 0},
	{M31_XCFGI_7_0, M31_PLL_LOCK_TIME, 0},
};

static const qcom_m31_data qcom_m31_v1_legacy = {
	.setup = qcom_m31_legacy_setup,
	.setup_count = ARRAY_SIZE(qcom_m31_legacy_setup),
	.override = qcom_m31_legacy_override,
	.override_count = ARRAY_SIZE(qcom_m31_legacy_override),
	.reset = qcom_m31_reset_sequence,
	.reset_count = ARRAY_SIZE(qcom_m31_reset_sequence),
	.fsel = 6,
	.supply_count = 3,
	.supply_names = {"vdd_refgen", "vdd", "vdda12"},
	.legacy = true,
};

static int qcom_m31_update_eud(qcom_m31_eusb2 *m31, bool enable)
{
	uint32_t value;

	if (!m31->eud_detect)
		return 0;
	value = mmio_read32((void *)(uintptr_t)m31->eud_detect->base);
	value = enable ? value | BIT(0) : value & ~BIT(0);
	mmio_write32((void *)(uintptr_t)m31->eud_detect->base, value);
	value = mmio_read32((void *)(uintptr_t)m31->eud_detect->base);
	return !!(value & BIT(0)) == enable ? 0 : EIO;
}

static int qcom_m31_update(qcom_m31_eusb2*m31,const qcom_m31_entry*entry){
	uint32_t value,expected;
	unsigned shift;
	if(entry->offset>m31->length||4U>m31->length-entry->offset||!entry->mask)
		return EFAULT;
	shift=(unsigned)__builtin_ctz(entry->mask);
	expected=(entry->value<<shift)&entry->mask;
	value=mmio_read32(m31->base+entry->offset);
	value=(value&~entry->mask)|expected;
	mmio_write32(m31->base+entry->offset,value);
	value=mmio_read32(m31->base+entry->offset)&entry->mask;
	return value==expected?0:EIO;
}

static int qcom_m31_write_sequence(
	qcom_m31_eusb2*m31,
	const qcom_m31_entry*entries,unsigned count
){
	int r;
	for(unsigned i=0;i<count;i++)if((r=qcom_m31_update(m31,&entries[i]))!=0)
		return r;
	return 0;
}

static int qcom_m31_disable_vregs(qcom_m31_eusb2 *m31)
{
	int r;

	for (unsigned int i = ARRAY_SIZE(m31->vregs); i-- > 0;) {
		if (m31->enabled_vregs & BIT(i)) {
			r = regulator_disable(m31->vregs[i]);
			if (r)
				return r;
			m31->enabled_vregs &= ~BIT(i);
		}
		if (m31->loaded_vregs & BIT(i)) {
			r = regulator_set_load(m31->vregs[i], 0);
			if (r)
				return r;
			m31->loaded_vregs &= ~BIT(i);
		}
	}
	return 0;
}

static int qcom_m31_enable_vregs(qcom_m31_eusb2 *m31)
{
	int r;

	for (unsigned int i = 0; i < m31->data->supply_count; i++) {
		if (m31->data->legacy) {
			int min = i == 2 ? 1200000 : m31->voltage_min;
			int max = i == 2 ? 1200000 : m31->voltage_max;

			r = regulator_set_load(m31->vregs[i], i == 2 ? 5905 : 7757);
			if (r)
				return r;
			m31->loaded_vregs |= BIT(i);
			r = regulator_set_voltage(m31->vregs[i], min, max);
			if (r)
				return r;
		}
		r = regulator_enable(m31->vregs[i]);
		if (r)
			return r;
		m31->enabled_vregs |= BIT(i);
	}
	if (m31->eud_detect) {
		m31->eud_detect_owned = true;
		return qcom_m31_update_eud(m31, true);
	}
	return 0;
}

static int qcom_m31_cleanup(qcom_m31_eusb2 *m31)
{
	int r;

	if (m31->reset_assert_needed) {
		r = reset_control_assert(m31->reset);
		if (r)
			return r;
		m31->reset_assert_needed = false;
	}
	if (m31->clock_enabled) {
		clk_disable_unprepare(m31->ref_clk);
		m31->clock_enabled = false;
	}
	if (m31->source_clock_enabled) {
		clk_disable_unprepare(m31->ref_clk_src);
		m31->source_clock_enabled = false;
	}
	if (m31->repeater_initialized) {
		r = phy_exit_checked(m31->repeater);
		if (r)
			return r;
		m31->repeater_initialized = false;
	}
	if (m31->eud_detect_owned) {
		r = qcom_m31_update_eud(m31, false);
		if (r)
			return r;
		m31->eud_detect_owned = false;
	}
	r = qcom_m31_disable_vregs(m31);
	if (r)
		return r;
	m31->initialized = false;
	return 0;
}

static int qcom_m31_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_m31_eusb2*m31=lane?lane->private:NULL;
	bool valid_mode;
	if(unlikely(!m31))return EINVAL;
	valid_mode=(mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS)||
		(mode>=PHY_MODE_USB_DEVICE&&mode<=PHY_MODE_USB_DEVICE_SS)||mode==PHY_MODE_USB_OTG;
	if(!valid_mode)return ENOTSUP;
	if(m31->initialized){
		int r=phy_set_mode(m31->repeater,mode,submode);
		if(r)return r;
	}
	m31->mode=mode;
	return 0;
}

static int qcom_m31_init_phy(phy*lane){
	qcom_m31_eusb2*m31=lane?lane->private:NULL;
	qcom_m31_entry fsel={M31_HS_PHY_CTRL_COMMON0,M31_FSEL_MASK,0};
	int cleanup, r;
	if(unlikely(!m31))return EINVAL;
	if(m31->initialized)return 0;
	/* Firmware may own an active embedded debug session. */
	if (m31->eud_enable && (mmio_read32((void *)(uintptr_t)m31->eud_enable->base) & BIT(0)))
		return EBUSY;
	r = qcom_m31_enable_vregs(m31);
	if (r)
		goto fail;
	r = phy_init(m31->repeater);
	m31->repeater_initialized = !r || phy_cleanup_pending(m31->repeater, PHY_CLEANUP_INIT);
	if (r)
		goto fail;
	if(m31->mode!=PHY_MODE_INVALID&&(r=phy_set_mode(m31->repeater,m31->mode,0))!=0)goto fail;
	if (m31->ref_clk_src) {
		r = clk_prepare_enable(m31->ref_clk_src);
		if (r)
			goto fail;
		m31->source_clock_enabled = true;
	}
	if (m31->ref_clk) {
		r = clk_prepare_enable(m31->ref_clk);
		if (r)
			goto fail;
		m31->clock_enabled = true;
	}
	if (m31->data->legacy)
		usleep(1500);
	m31->reset_assert_needed = true;
	if((r=reset_control_assert(m31->reset))!=0)goto fail;
	usleep(m31->data->legacy ? 100 : 5);
	if((r=reset_control_deassert(m31->reset))!=0)goto fail;
	if((r=qcom_m31_write_sequence(m31,m31->data->setup,m31->data->setup_count))!=0)goto fail;
	fsel.value=m31->data->fsel;
	if((r=qcom_m31_update(m31,&fsel))!=0)goto fail;
	if((r=qcom_m31_write_sequence(m31,m31->data->override,m31->data->override_count))!=0)goto fail;
	r = qcom_m31_write_sequence(m31, m31->param_override, m31->param_override_count);
	if (r)
		goto fail;
	if((r=qcom_m31_write_sequence(m31,m31->data->reset,m31->data->reset_count))!=0)goto fail;
	m31->initialized=true;
	return 0;
fail:
	cleanup = qcom_m31_cleanup(m31);
	if (cleanup) {
		dev_warn(m31->dev, "PHY init failed %d; cleanup failed %d", r, cleanup);
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_INIT);
		return cleanup;
	}
	return r;
}

static int qcom_m31_exit_phy(phy *lane)
{
	qcom_m31_eusb2 *m31 = lane ? lane->private : NULL;

	return m31 ? qcom_m31_cleanup(m31) : EINVAL;
}

static const phy_ops qcom_m31_ops = {
    .init = qcom_m31_init_phy,
    .exit_checked = qcom_m31_exit_phy,
    .set_mode = qcom_m31_set_mode,
};

static int qcom_m31_put_resources(qcom_m31_eusb2 *m31)
{
	int r;

	if (m31->initialized || m31->repeater_initialized || m31->clock_enabled ||
	    m31->reset_assert_needed || m31->enabled_vregs || m31->loaded_vregs ||
	    m31->source_clock_enabled || m31->eud_detect_owned)
		return EBUSY;
	r = phy_put_checked(m31->repeater);
	if (r)
		return r;
	m31->repeater = NULL;
	for(unsigned i=0;i<ARRAY_SIZE(m31->vregs);i++){
		r = regulator_put_checked(m31->vregs[i]);
		if (r)
			return r;
		m31->vregs[i]=NULL;
	}
	reset_control_put(m31->reset),m31->reset=NULL;
	clk_put(m31->ref_clk),m31->ref_clk=NULL;
	clk_put(m31->ref_clk_src);
	m31->ref_clk_src = NULL;
	free(m31->param_override);
	m31->param_override = NULL;
	m31->param_override_count = 0;
	return 0;
}

static device_mem *qcom_m31_named_resource(device *dev, const char *name)
{
	fdt tree = of_node_get_fdt(&dev->of);
	device_mem *resource = dev->res;
	int index;

	if (!tree)
		return NULL;
	index = fdt_stringlist_search(tree, dev->of.node, "reg-names", name);
	if (index < 0)
		return NULL;
	while (resource && index--)
		resource = resource->next;
	return resource;
}

static int qcom_m31_parse_legacy(qcom_m31_eusb2 *m31)
{
	fdt tree = of_node_get_fdt(&m31->dev->of);
	const fdt32_t *levels, *overrides;
	int length;

	if (!tree)
		return ENODEV;
	levels = fdt_getprop(tree, m31->dev->of.node, "qcom,vdd-voltage-level", &length);
	if (!levels || length != 3 * sizeof(*levels) || !fdt32_to_cpu(levels[1]) ||
	    fdt32_to_cpu(levels[2]) > INT_MAX ||
	    fdt32_to_cpu(levels[0]) > fdt32_to_cpu(levels[1]) ||
	    fdt32_to_cpu(levels[1]) > fdt32_to_cpu(levels[2]))
		return EINVAL;
	m31->voltage_min = (int)fdt32_to_cpu(levels[1]);
	m31->voltage_max = (int)fdt32_to_cpu(levels[2]);
	m31->eud_enable = qcom_m31_named_resource(m31->dev, "eud_enable_reg");
	m31->eud_detect = qcom_m31_named_resource(m31->dev, "eud_detect_reg");
	if (!m31->eud_detect || m31->eud_detect->length < 4 ||
	    (m31->eud_enable && m31->eud_enable->length < 4))
		return EINVAL;
	overrides = fdt_getprop(tree, m31->dev->of.node, "qcom,param-override-seq", &length);
	if (!overrides)
		return length == -FDT_ERR_NOTFOUND ? 0 : EINVAL;
	if (length <= 0 || length % (2 * sizeof(*overrides)) ||
	    (unsigned int)length / (2 * sizeof(*overrides)) > 128)
		return EINVAL;
	m31->param_override_count = (unsigned int)length / (2 * sizeof(*overrides));
	m31->param_override = zalloc(m31->param_override_count * sizeof(*m31->param_override));
	if (!m31->param_override)
		return ENOMEM;
	for (unsigned int i = 0; i < m31->param_override_count; i++) {
		uint32_t offset = fdt32_to_cpu(overrides[2 * i]);

		if (offset % 4 || offset > m31->length || 4 > m31->length - offset ||
		    offset > UINT16_MAX)
			return EINVAL;
		m31->param_override[i] = (qcom_m31_entry){
			.offset = (uint16_t)offset,
			.mask = UINT32_MAX,
			.value = fdt32_to_cpu(overrides[2 * i + 1]),
		};
	}
	return 0;
}

static int qcom_m31_probe(device*dev){
	qcom_m31_eusb2*m31;
	device_mem *resource;
	int r;
	if(unlikely(!dev||!(m31=dev->data)||!dev->res))return EINVAL;
	m31->dev = dev;
	m31->data = dev->of.match ? dev->of.match->data : NULL;
	if (!m31->data)
		return EINVAL;
	resource = m31->data->legacy ? qcom_m31_named_resource(dev, "eusb2_phy_base") : dev->res;
	if (!resource || resource->length < M31_LAST_REGISTER + 4U || resource->length > SIZE_MAX)
		return EINVAL;
	m31->base = (uint8_t *)(uintptr_t)resource->base;
	m31->length = (size_t)resource->length;
	if (m31->data->legacy) {
		r = qcom_m31_parse_legacy(m31);
		if (r)
			goto fail;
	}
	m31->reset = reset_control_get(dev, m31->data->legacy ? "phy_reset" : NULL);
	if (!m31->reset) {
		r = errno ? errno : EPROBE_DEFER;
		goto fail;
	}
	if (m31->data->legacy) {
		m31->ref_clk_src = clk_get(dev, "ref_clk_src");
		if (!m31->ref_clk_src) {
			r = errno ? errno : EPROBE_DEFER;
			goto fail;
		}
		m31->ref_clk = clk_get_optional(dev, "ref_clk");
	} else {
		m31->ref_clk = clk_get(dev, "ref");
	}
	if (!m31->ref_clk && (!m31->data->legacy || errno)) {
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	for (unsigned int i = 0; i < m31->data->supply_count; i++) {
		m31->vregs[i] = regulator_get(dev, m31->data->supply_names[i]);
		if(!m31->vregs[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	m31->repeater =
		m31->data->legacy ? phy_get_fixed(dev, "usb-repeater", 0, 0) : phy_get(dev, NULL);
	if(!m31->repeater){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	m31->lane=(phy){.dev=dev,.ops=&qcom_m31_ops,.private=m31};
	m31->lanes[0]=&m31->lane;
	m31->provider=(phy_provider){
		.dev=dev,
		.phys=m31->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&m31->provider))!=0)goto fail;
	dev_info(dev,"Qualcomm M31 eUSB2 PHY registered");
	return 0;
fail: {
	int cleanup = qcom_m31_put_resources(m31);

	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
}
	return r;
}

static int qcom_m31_remove(device*dev){
	qcom_m31_eusb2*m31=dev?dev->data:NULL;
	int r;
	if(!m31)return EINVAL;
	if (m31->provider.registered) {
		/* A failed owner init may have no consumer reference. */
		if (!m31->lane.get_count && !m31->lane.power_count &&
		    (m31->lane.init_count || phy_cleanup_pending(&m31->lane, PHY_CLEANUP_INIT))) {
			r = phy_exit_checked(&m31->lane);
			if (r)
				return r;
		}
		r = phy_provider_unregister(&m31->provider);
		if (r)
			return r;
	}
	return qcom_m31_put_resources(m31);
}

static const of_match qcom_m31_of_match[] = {
	{"qcom,sm8750-m31-eusb2-phy", &qcom_m31_v1},
	{"qcom,usb-m31-eusb2-phy", &qcom_m31_v1_legacy},
	{NULL, NULL},
};

static driver qcom_m31_driver={
	.id="qcom-m31-eusb2",
	.name="Qualcomm M31 eUSB2 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_m31_eusb2),
	.probe=qcom_m31_probe,
	.remove=qcom_m31_remove,
	.of=(of_match*)qcom_m31_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_m31_driver);
