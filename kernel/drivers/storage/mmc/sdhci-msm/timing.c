/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm SDCC DLL timing, phase selection, and UHS tuning. */

#include "sdhci-msm.h"

#define QCOM_SDCC_DLL_POLL 50U
#define QCOM_SDCC_TUNING_RETRIES 10U

static void qcom_sdhci_set_cdr(qcom_sdhci *sdhci, bool enable)
{
	uint32_t config;

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	if (enable)
		config = (config | CORE_CDR_EN) & ~CORE_CDR_EXT_EN;
	else
		config = (config | CORE_CDR_EXT_EN) & ~CORE_CDR_EN;
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config);
}

static int qcom_sdhci_poll_ck_out(qcom_sdhci *sdhci, bool set)
{
	unsigned spins = QCOM_SDCC_DLL_POLL;

	while (!!(qcom_core_read(sdhci, sdhci->offsets->dll_config) &
		  CORE_CK_OUT_EN) != set) {
		if (!--spins)
			return ETIMEDOUT;
		usleep(1);
	}
	return 0;
}

static void qcom_sdhci_cm_dll_set_freq(qcom_sdhci *sdhci)
{
	uint32_t config, freq = 0;

	if (sdhci->current_clock <= 112000000U)
		freq = 0;
	else if (sdhci->current_clock <= 125000000U)
		freq = 1;
	else if (sdhci->current_clock <= 137000000U)
		freq = 2;
	else if (sdhci->current_clock <= 150000000U)
		freq = 3;
	else if (sdhci->current_clock <= 162000000U)
		freq = 4;
	else if (sdhci->current_clock <= 175000000U)
		freq = 5;
	else if (sdhci->current_clock <= 187000000U)
		freq = 6;
	else if (sdhci->current_clock <= 200000000U)
		freq = 7;

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	config &= ~CMUX_SHIFT_PHASE_MASK;
	config |= freq << CMUX_SHIFT_PHASE_SHIFT;
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config);
}

int qcom_sdhci_dll_init(qcom_sdhci *sdhci)
{
	uint32_t config;
	unsigned spins = QCOM_SDCC_DLL_POLL;

	config = qcom_core_read(sdhci, sdhci->offsets->vendor_spec);
	qcom_core_write(sdhci, sdhci->offsets->vendor_spec,
			config & ~CORE_CLK_PWRSAVE);

	if (sdhci->dll_config)
		qcom_core_write(sdhci, sdhci->offsets->dll_config,
				sdhci->dll_config);

	if (sdhci->use_14lpp_dll_reset) {
		config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
		qcom_core_write(sdhci, sdhci->offsets->dll_config,
				config & ~CORE_CK_OUT_EN);
		config = qcom_core_read(sdhci, sdhci->offsets->dll_config_2);
		qcom_core_write(sdhci, sdhci->offsets->dll_config_2,
				config | CORE_DLL_CLOCK_DISABLE);
	}

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config | CORE_DLL_RST);
	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config | CORE_DLL_PDN);

	if (!sdhci->dll_config)
		qcom_sdhci_cm_dll_set_freq(sdhci);

	if (sdhci->use_14lpp_dll_reset && sdhci->xo_clk) {
		uint64_t xo = clk_get_rate(sdhci->xo_clk);
		uint64_t mclk = sdhci->current_clock * 4ULL;

		if (xo) {
			config = qcom_core_read(sdhci,
						sdhci->offsets->dll_config_2);
			if (config & CORE_FLL_CYCLE_CNT)
				mclk *= 2ULL;
			mclk = (mclk + xo / 2) / xo;
			config &= ~(0xffU << 10);
			config |= (uint32_t)mclk << 10;
			qcom_core_write(sdhci, sdhci->offsets->dll_config_2,
					config);
			usleep(5);
		}
	}

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config & ~CORE_DLL_RST);
	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config & ~CORE_DLL_PDN);

	if (sdhci->use_14lpp_dll_reset) {
		if (!sdhci->dll_config)
			qcom_sdhci_cm_dll_set_freq(sdhci);
		config = qcom_core_read(sdhci, sdhci->offsets->dll_config_2);
		qcom_core_write(sdhci, sdhci->offsets->dll_config_2,
				config & ~CORE_DLL_CLOCK_DISABLE);
	}

	if (sdhci->has_dll_hsr) {
		config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
		qcom_core_write(sdhci, sdhci->offsets->dll_config,
				config | (sdhci->dll_hsr[0] & 0xffffU));
	}

	if (sdhci->uses_tassadar_dll) {
		uint32_t usr_ctl = DLL_USR_CTL_POR_VAL | FINE_TUNE_MODE_EN |
			ENABLE_DLL_LOCK_STATUS | BIAS_OK_SIGNAL;

		if (sdhci->has_dll_hsr) {
			usr_ctl = sdhci->dll_hsr[3];
			qcom_core_write(sdhci, sdhci->offsets->dll_config_3,
					sdhci->dll_hsr[2]);
		}
		qcom_core_write(sdhci, sdhci->offsets->dll_usr_ctl, usr_ctl);
		config = qcom_core_read(sdhci, sdhci->offsets->dll_config_3);
		if (!sdhci->has_dll_hsr) {
			config &= ~0xffU;
			if (sdhci->current_clock < 150000000U)
				config |= DLL_CONFIG_3_LOW_FREQ_VAL;
			else
				config |= DLL_CONFIG_3_HIGH_FREQ_VAL;
		}
		qcom_core_write(sdhci, sdhci->offsets->dll_config_3, config);
	}

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config | CORE_DLL_EN);
	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config | CORE_CK_OUT_EN);

	while (!(qcom_core_read(sdhci, sdhci->offsets->dll_status) &
		 CORE_DLL_LOCK)) {
		if (!--spins)
			return ETIMEDOUT;
		usleep(1);
	}
	return 0;
}

int qcom_sdhci_set_dll_phase(qcom_sdhci *sdhci, unsigned phase)
{
	static const uint8_t grey_coded_phase[] = {
		0x0, 0x1, 0x3, 0x2, 0x6, 0x7, 0x5, 0x4,
		0xc, 0xd, 0xf, 0xe, 0xa, 0xb, 0x9, 0x8,
	};
	uint32_t config;
	int r;

	if (phase >= QCOM_SDCC_TUNING_PHASES)
		return EINVAL;

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	config &= ~(CORE_CDR_EN | CORE_CK_OUT_EN);
	config |= CORE_CDR_EXT_EN | CORE_DLL_EN;
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config);
	if ((r = qcom_sdhci_poll_ck_out(sdhci, false)))
		return r;

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	config &= ~CDR_SELEXT_MASK;
	config |= grey_coded_phase[phase] << CDR_SELEXT_SHIFT;
	qcom_core_write(sdhci, sdhci->offsets->dll_config, config | CORE_CK_OUT_EN);
	if ((r = qcom_sdhci_poll_ck_out(sdhci, true)))
		return r;

	qcom_sdhci_set_cdr(sdhci, true);
	return 0;
}

void qcom_sdhci_invalidate_tuning(qcom_sdhci *sdhci)
{
	sdhci->tuning_done = false;
	sdhci->saved_tuning_phase = 0;
	sdhci->calibration_done = false;
}

static int qcom_sdhci_poll_ddr_lock(qcom_sdhci *sdhci)
{
	unsigned spins = QCOM_SDCC_DDR_CAL_TIMEOUT_US;

	while (!(qcom_core_read(sdhci, sdhci->offsets->dll_status) &
		 CORE_DDR_DLL_LOCK)) {
		if (!--spins)
			return ETIMEDOUT;
		usleep(1);
	}
	return 0;
}

static int qcom_sdhci_cm_dll_sdc4_calibration(qcom_sdhci *sdhci)
{
	uint32_t ddr_cfg = DDR_CONFIG_POR_VAL;
	uint32_t offset, config;
	int r;

	if (sdhci->has_dll_hsr && sdhci->dll_hsr[4])
		ddr_cfg = sdhci->dll_hsr[4];
	else if (sdhci->ddr_config)
		ddr_cfg = sdhci->ddr_config;
	offset = sdhci->updated_ddr_cfg ? sdhci->offsets->ddr_config :
		sdhci->offsets->ddr_config_old;
	qcom_core_write(sdhci, offset, ddr_cfg);

	if (sdhci->host.enhanced_strobe) {
		config = qcom_core_read(sdhci, sdhci->offsets->ddr_200_cfg);
		qcom_core_write(sdhci, sdhci->offsets->ddr_200_cfg,
				config | CORE_CMDIN_RCLK_EN);
	}

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config_2);
	qcom_core_write(sdhci, sdhci->offsets->dll_config_2,
			config | CORE_DDR_CAL_EN);
	if ((r = qcom_sdhci_poll_ddr_lock(sdhci)))
		return r;

	if (!sdhci->use_14lpp_dll_reset) {
		config = qcom_core_read(sdhci, sdhci->offsets->vendor_spec3);
		qcom_core_write(sdhci, sdhci->offsets->vendor_spec3,
				config | CORE_PWRSAVE_DLL);
	}
	mem_barrier();
	return 0;
}

static int qcom_sdhci_cdclp533_calibration(qcom_sdhci *sdhci)
{
	unsigned spins = QCOM_SDCC_CDC_CAL_TIMEOUT_US;
	uint32_t config;
	int r;

	if ((r = qcom_sdhci_dll_init(sdhci)))
		return r;
	if ((r = qcom_sdhci_set_dll_phase(sdhci, sdhci->saved_tuning_phase)))
		return r;

	config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
	qcom_core_write(sdhci, sdhci->offsets->dll_config,
			config | CORE_CMD_DAT_TRACK_SEL);
	config = qcom_core_read(sdhci, sdhci->offsets->ddr_200_cfg);
	qcom_core_write(sdhci, sdhci->offsets->ddr_200_cfg,
			config & ~CORE_CDC_T4_DLY_SEL);
	config = qcom_core_read(sdhci, CORE_CSR_CDC_GEN_CFG);
	qcom_core_write(sdhci, CORE_CSR_CDC_GEN_CFG,
			config & ~CORE_CDC_SWITCH_BYPASS_OFF);
	config = qcom_core_read(sdhci, CORE_CSR_CDC_GEN_CFG);
	qcom_core_write(sdhci, CORE_CSR_CDC_GEN_CFG,
			config | CORE_CDC_SWITCH_RC_EN);
	config = qcom_core_read(sdhci, sdhci->offsets->ddr_200_cfg);
	qcom_core_write(sdhci, sdhci->offsets->ddr_200_cfg,
			config & ~CORE_START_CDC_TRAFFIC);

	qcom_core_write(sdhci, CORE_CSR_CDC_CTLR_CFG0, 0x11800ecU);
	qcom_core_write(sdhci, CORE_CSR_CDC_CTLR_CFG1, 0x3011111U);
	qcom_core_write(sdhci, CORE_CSR_CDC_CAL_TIMER_CFG0, 0x1201000U);
	qcom_core_write(sdhci, CORE_CSR_CDC_CAL_TIMER_CFG1, 0x4U);
	qcom_core_write(sdhci, CORE_CSR_CDC_REFCOUNT_CFG, 0xcb732020U);
	qcom_core_write(sdhci, CORE_CSR_CDC_COARSE_CAL_CFG, 0xb19U);
	qcom_core_write(sdhci, CORE_CSR_CDC_DELAY_CFG, 0x4e2U);
	qcom_core_write(sdhci, CORE_CDC_OFFSET_CFG, 0U);
	qcom_core_write(sdhci, CORE_CDC_SLAVE_DDA_CFG, 0x16334U);

	config = qcom_core_read(sdhci, CORE_CSR_CDC_CTLR_CFG0);
	qcom_core_write(sdhci, CORE_CSR_CDC_CTLR_CFG0,
			config | CORE_SW_TRIG_FULL_CALIB);
	config = qcom_core_read(sdhci, CORE_CSR_CDC_CTLR_CFG0);
	qcom_core_write(sdhci, CORE_CSR_CDC_CTLR_CFG0,
			config & ~CORE_SW_TRIG_FULL_CALIB);
	config = qcom_core_read(sdhci, CORE_CSR_CDC_CTLR_CFG0);
	qcom_core_write(sdhci, CORE_CSR_CDC_CTLR_CFG0,
			config | CORE_HW_AUTOCAL_ENA);
	config = qcom_core_read(sdhci, CORE_CSR_CDC_CAL_TIMER_CFG0);
	qcom_core_write(sdhci, CORE_CSR_CDC_CAL_TIMER_CFG0,
			config | CORE_TIMER_ENA);

	while (!(qcom_core_read(sdhci, CORE_CSR_CDC_STATUS0) &
		 CORE_CALIBRATION_DONE)) {
		if (!--spins)
			return ETIMEDOUT;
		usleep(1);
	}
	if (qcom_core_read(sdhci, CORE_CSR_CDC_STATUS0) &
	    CORE_CDC_ERROR_CODE_MASK)
		return EINVAL;

	config = qcom_core_read(sdhci, sdhci->offsets->ddr_200_cfg);
	qcom_core_write(sdhci, sdhci->offsets->ddr_200_cfg,
			config | CORE_START_CDC_TRAFFIC);
	return 0;
}

int qcom_sdhci_hs400_calibrate(qcom_sdhci *sdhci)
{
	uint32_t config;
	int r;

	if (sdhci->host.timing != MMC_TIMING_MMC_HS400)
		return EINVAL;
	if (!sdhci->host.enhanced_strobe && !sdhci->tuning_done)
		return EINVAL;
	if (sdhci->use_cdclp533)
		return qcom_sdhci_cdclp533_calibration(sdhci);

	if ((r = qcom_sdhci_dll_init(sdhci)))
		return r;
	if (!sdhci->host.enhanced_strobe) {
		if ((r = qcom_sdhci_set_dll_phase(sdhci,
						  sdhci->saved_tuning_phase)))
			return r;
		config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
		qcom_core_write(sdhci, sdhci->offsets->dll_config,
				config | CORE_CMD_DAT_TRACK_SEL);
	}
	return qcom_sdhci_cm_dll_sdc4_calibration(sdhci);
}

void qcom_sdhci_select_hc_mode(qcom_sdhci *sdhci)
{
	uint32_t config;

	config = qcom_core_read(sdhci, sdhci->offsets->vendor_spec);
	config &= ~(CORE_HC_MCLK_SEL_MASK | CORE_HC_SELECT_IN_MASK);
	config &= ~CORE_HC_SELECT_IN_EN;
	if (sdhci->host.timing == MMC_TIMING_MMC_HS400) {
		config |= CORE_HC_MCLK_SEL_HS400;
		if (sdhci->tuning_done || sdhci->host.enhanced_strobe)
			config |= CORE_HC_SELECT_IN_HS400 |
				CORE_HC_SELECT_IN_EN;
	} else {
		config |= CORE_HC_MCLK_SEL_DFLT;
	}
	qcom_core_write(sdhci, sdhci->offsets->vendor_spec, config);
	mem_barrier();
}

/*
 * Feed the sorted list of working phases through the same cyclic-window
 * merge and three-quarter selection used by the hardware programming
 * reference, so a window spanning phase 15/0 is treated as contiguous.
 */
int qcom_sdhci_find_phase(const uint8_t *phase_table, unsigned total,
			  unsigned *selected)
{
	uint8_t ranges[QCOM_SDCC_TUNING_PHASES][QCOM_SDCC_TUNING_PHASES];
	uint8_t per_row[QCOM_SDCC_TUNING_PHASES];
	unsigned row = 0, col = 0, best_row = 0, best = 0;
	unsigned phase_0_row = 0, phase_15_row = 0;
	bool phase_0_found = false, phase_15_found = false;
	unsigned cnt, i, count;

	if (!phase_table || !selected || !total || total > QCOM_SDCC_TUNING_PHASES)
		return EINVAL;

	memzero(ranges, sizeof(ranges));
	memzero(per_row, sizeof(per_row));
	for (cnt = 0; cnt < total; cnt++) {
		ranges[row][col] = phase_table[cnt];
		per_row[row]++;
		col++;
		if (cnt + 1 == total)
			continue;
		if (phase_table[cnt] + 1 != phase_table[cnt + 1])
			row++, col = 0;
	}

	if (!ranges[0][0]) {
		phase_0_found = true;
		for (cnt = 1; cnt <= row; cnt++) {
			for (i = 0; i < per_row[cnt]; i++) {
				if (ranges[cnt][i] ==
				    QCOM_SDCC_TUNING_PHASES - 1) {
					phase_15_found = true;
					phase_15_row = cnt;
					break;
				}
			}
		}
	}

	if (phase_0_found && phase_15_found) {
		unsigned low = per_row[phase_0_row];
		unsigned high = per_row[phase_15_row];

		if (low + high >= QCOM_SDCC_TUNING_PHASES)
			return EINVAL;
		for (cnt = 0, i = high; cnt < low; cnt++, i++)
			ranges[phase_15_row][i] = ranges[phase_0_row][cnt];
		per_row[phase_0_row] = 0;
		per_row[phase_15_row] = high + low;
	}

	for (cnt = 0; cnt <= row; cnt++) {
		if (per_row[cnt] > best) {
			best = per_row[cnt];
			best_row = cnt;
		}
	}
	if (!best)
		return EINVAL;

	count = (best * 3) / 4;
	if (count)
		count--;
	if (ranges[best_row][count] >= QCOM_SDCC_TUNING_PHASES)
		return EINVAL;
	*selected = ranges[best_row][count];
	return 0;
}

bool qcom_sdhci_tuning_needed(qcom_sdhci *sdhci)
{
	mmc_host *host = &sdhci->host;

	if (host->timing == MMC_TIMING_UHS_SDR50 && sdhci->sdr50_needs_tuning)
		return true;
	if (sdhci->current_clock <= QCOM_SDCC_TUNING_CLOCK)
		return false;
	return host->timing == MMC_TIMING_UHS_SDR104 ||
		host->timing == MMC_TIMING_MMC_HS200;
}

int qcom_sdhci_execute_tuning(mmc_host *host, uint32_t opcode)
{
	qcom_sdhci *sdhci = container_of(host, qcom_sdhci, host);
	uint8_t phases[QCOM_SDCC_TUNING_PHASES];
	unsigned count, selected, retries = QCOM_SDCC_TUNING_RETRIES;
	int r;

	if (!qcom_sdhci_tuning_needed(sdhci)) {
		sdhci->use_cdr = false;
		qcom_sdhci_set_cdr(sdhci, false);
		return 0;
	}

	sdhci->use_cdr = true;
	sdhci->tuning_done = false;
	for (;;) {
		if ((r = qcom_sdhci_dll_init(sdhci)))
			return r;
		count = 0;
		for (unsigned phase = 0; phase < QCOM_SDCC_TUNING_PHASES; phase++) {
			if ((r = qcom_sdhci_set_dll_phase(sdhci, phase)))
				return r;
			if (!mmc_send_tuning(host, opcode))
				phases[count++] = phase;
		}
		if (count && count != QCOM_SDCC_TUNING_PHASES)
			break;
		if (!--retries)
			break;
	}
	if (!count)
		return EIO;

	if ((r = qcom_sdhci_find_phase(phases, count, &selected)))
		return r;
	if ((r = qcom_sdhci_set_dll_phase(sdhci, selected)))
		return r;
	sdhci->saved_tuning_phase = selected;
	sdhci->tuning_done = true;
	return 0;
}

void qcom_sdhci_timing_init(qcom_sdhci *sdhci)
{
	uint16_t version = qcom_read16(sdhci, SDHCI_HOST_VERSION);
	uint32_t caps1 = 0;
	unsigned caps = MMC_CAP_4_BIT_DATA;

	if ((version & 0xffU) >= 3U)
		caps1 = qcom_read32(sdhci, SDHCI_CAPABILITIES_1);
	if (sdhci->caps & SDHCI_CAN_DO_8BIT)
		caps |= MMC_CAP_8_BIT_DATA;
	if (sdhci->caps & SDHCI_CAN_DO_HISPD)
		caps |= MMC_CAP_SD_HIGHSPEED | MMC_CAP_MMC_HIGHSPEED;
	if (sdhci->dev &&
	    ((sdhci->supports_1v8 &&
	      qcom_sdhci_dt_bool(sdhci->dev, "mmc-ddr-1_8v")) ||
	     (sdhci->supports_3v &&
	      qcom_sdhci_dt_bool(sdhci->dev, "mmc-ddr-3_3v"))))
		caps |= MMC_CAP_MMC_DDR52;
	if (sdhci->supports_1v8 && sdhci->dev &&
	    qcom_sdhci_dt_bool(sdhci->dev, "mmc-hs200-1_8v"))
		caps |= MMC_CAP_MMC_HS200;
	if ((caps & MMC_CAP_MMC_HS200) && sdhci->dev &&
	    qcom_sdhci_dt_bool(sdhci->dev, "mmc-hs400-1_8v"))
		caps |= MMC_CAP_MMC_HS400;
	if ((caps & MMC_CAP_MMC_HS400) && !sdhci->use_cdclp533 &&
	    sdhci->dev &&
	    qcom_sdhci_dt_bool(sdhci->dev, "mmc-hs400-enhanced-strobe"))
		caps |= MMC_CAP_MMC_HS400ES;
	if (sdhci->supports_1v8) {
		if (caps1 & SDHCI_SUPPORT_SDR104)
			caps |= MMC_CAP_UHS_SDR104 | MMC_CAP_UHS_SDR50;
		else if (caps1 & SDHCI_SUPPORT_SDR50)
			caps |= MMC_CAP_UHS_SDR50;
		if (caps1 & (SDHCI_SUPPORT_SDR104 | SDHCI_SUPPORT_SDR50 |
			     SDHCI_SUPPORT_DDR50))
			caps |= MMC_CAP_UHS_SDR12 | MMC_CAP_UHS_SDR25;
		if (caps1 & SDHCI_SUPPORT_DDR50)
			caps |= MMC_CAP_UHS_DDR50;
	}
	sdhci->sdr50_needs_tuning = !!(caps1 & SDHCI_USE_SDR50_TUNING);
	sdhci->host.caps = caps;
}

int qcom_sdhci_set_timing(mmc_host *host, mmc_timing timing)
{
	qcom_sdhci *sdhci = container_of(host, qcom_sdhci, host);
	bool keep_tuning;
	uint16_t ctrl;
	uint32_t config;

	if ((unsigned)timing >= MMC_TIMING_MAX)
		return EINVAL;

	ctrl = qcom_read16(sdhci, SDHCI_HOST_CONTROL2) & ~SDHCI_CTRL_UHS_MASK;
	switch (timing) {
	case MMC_TIMING_UHS_SDR12:
		ctrl |= SDHCI_CTRL_UHS_SDR12;
		break;
	case MMC_TIMING_UHS_SDR25:
		ctrl |= SDHCI_CTRL_UHS_SDR25;
		break;
	case MMC_TIMING_UHS_SDR50:
		ctrl |= SDHCI_CTRL_UHS_SDR50;
		break;
	case MMC_TIMING_UHS_SDR104:
	case MMC_TIMING_MMC_HS200:
	case MMC_TIMING_MMC_HS400:
		ctrl |= SDHCI_CTRL_UHS_SDR104;
		break;
	case MMC_TIMING_UHS_DDR50:
	case MMC_TIMING_MMC_DDR52:
		ctrl |= SDHCI_CTRL_UHS_DDR50;
		break;
	default:
		break;
	}
	qcom_write16(sdhci, SDHCI_HOST_CONTROL2, ctrl);

	/* An eMMC goes from HS200 to HS400 by way of high speed. */
	keep_tuning = timing == MMC_TIMING_MMC_HS200 ||
		timing == MMC_TIMING_MMC_HS400 ||
		(timing == MMC_TIMING_MMC_HS &&
		 host->timing == MMC_TIMING_MMC_HS200);
	sdhci->calibration_done = false;
	if (!keep_tuning) {
		sdhci->tuning_done = false;
		sdhci->saved_tuning_phase = 0;
	}
	if (!qcom_sdhci_tuning_needed(sdhci)) {
		sdhci->use_cdr = false;
		qcom_sdhci_set_cdr(sdhci, false);
		if (sdhci->current_clock <= QCOM_SDCC_TUNING_CLOCK) {
			config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
			qcom_core_write(sdhci, sdhci->offsets->dll_config,
					config | CORE_DLL_RST);
			config = qcom_core_read(sdhci, sdhci->offsets->dll_config);
			qcom_core_write(sdhci, sdhci->offsets->dll_config,
					config | CORE_DLL_PDN);
		}
	}
	return 0;
}
