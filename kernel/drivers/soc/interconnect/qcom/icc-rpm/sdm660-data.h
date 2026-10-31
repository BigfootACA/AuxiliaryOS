/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generated from Linux mainline Qualcomm SDM660 interconnect data. */
#ifndef QCOM_ICC_RPM_SDM660_DATA_H
#define QCOM_ICC_RPM_SDM660_DATA_H

#include"qcom-icc-rpm.h"

static const uint16_t sdm660_mas_ipa_links[]={33};
static const uint16_t sdm660_mas_cnoc_a2noc_links[]={33};
static const uint16_t sdm660_mas_sdcc_1_links[]={33};
static const uint16_t sdm660_mas_sdcc_2_links[]={33};
static const uint16_t sdm660_mas_blsp_1_links[]={33};
static const uint16_t sdm660_mas_blsp_2_links[]={33};
static const uint16_t sdm660_mas_ufs_links[]={33};
static const uint16_t sdm660_mas_usb_hs_links[]={33};
static const uint16_t sdm660_mas_usb3_links[]={33};
static const uint16_t sdm660_mas_crypto_links[]={33};
static const uint16_t sdm660_mas_gnoc_bimc_links[]={34};
static const uint16_t sdm660_mas_oxili_links[]={35,34,36};
static const uint16_t sdm660_mas_mnoc_bimc_links[]={35,34,36};
static const uint16_t sdm660_mas_snoc_bimc_links[]={35,34};
static const uint16_t sdm660_mas_pimem_links[]={35,34};
static const uint16_t sdm660_mas_snoc_cnoc_links[]={53,49,52,70,56,41,58,51,55,38,67,63,62,48,39,47,54,59,43,69,57,40,68,66,64,60,65,61,42,45,44,46,50};
static const uint16_t sdm660_mas_qdss_dap_links[]={53,49,52,70,56,41,58,51,55,38,67,63,62,48,39,47,54,59,43,69,57,40,68,66,64,60,65,61,42,45,44,37,46,50};
static const uint16_t sdm660_mas_apss_proc_links[]={72,71};
static const uint16_t sdm660_mas_cnoc_mnoc_mmss_cfg_links[]={76,77,74,84,73,82,83,81,79,80,75,78};
static const uint16_t sdm660_mas_cnoc_mnoc_cfg_links[]={86};
static const uint16_t sdm660_mas_cpp_links[]={85};
static const uint16_t sdm660_mas_jpeg_links[]={85};
static const uint16_t sdm660_mas_mdp_p0_links[]={85};
static const uint16_t sdm660_mas_mdp_p1_links[]={85};
static const uint16_t sdm660_mas_venus_links[]={85};
static const uint16_t sdm660_mas_vfe_links[]={85};
static const uint16_t sdm660_mas_qdss_etr_links[]={95,94,93,92};
static const uint16_t sdm660_mas_qdss_bam_links[]={95,94,93,92};
static const uint16_t sdm660_mas_snoc_cfg_links[]={97};
static const uint16_t sdm660_mas_bimc_snoc_links[]={95,91,96,88,87,90,93,89,94};
static const uint16_t sdm660_mas_gnoc_snoc_links[]={95,91,96,88,87,90,93,89,94};
static const uint16_t sdm660_mas_a2noc_snoc_links[]={95,91,96,88,87,92,90,93,89,94};
static const uint16_t sdm660_slv_a2noc_snoc_links[]={31};
static const uint16_t sdm660_slv_bimc_snoc_links[]={30};
static const uint16_t sdm660_slv_cnoc_a2noc_links[]={2};
static const uint16_t sdm660_slv_cnoc_mnoc_cfg_links[]={20};
static const uint16_t sdm660_slv_cnoc_mnoc_mmss_cfg_links[]={19};
static const uint16_t sdm660_slv_gnoc_bimc_links[]={11};
static const uint16_t sdm660_slv_gnoc_snoc_links[]={32};
static const uint16_t sdm660_slv_mnoc_bimc_links[]={13};
static const uint16_t sdm660_slv_snoc_bimc_links[]={14};
static const uint16_t sdm660_slv_snoc_cnoc_links[]={16};

static const qcom_icc_rpm_node sdm660_nodes[]={
	{.name="mas_ipa",.id=1,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_ipa_links,.mas_rpm_id=59,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_cnoc_a2noc",.id=2,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_cnoc_a2noc_links,.mas_rpm_id=146,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_sdcc_1",.id=3,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_sdcc_1_links,.mas_rpm_id=33,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_sdcc_2",.id=4,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_sdcc_2_links,.mas_rpm_id=35,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_blsp_1",.id=5,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_mas_blsp_1_links,.mas_rpm_id=41,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_blsp_2",.id=6,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_mas_blsp_2_links,.mas_rpm_id=39,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_ufs",.id=7,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_ufs_links,.mas_rpm_id=68,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_usb_hs",.id=8,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_usb_hs_links,.mas_rpm_id=42,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_usb3",.id=9,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_usb3_links,.mas_rpm_id=32,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_crypto",.id=10,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_mas_crypto_links,.mas_rpm_id=23,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_gnoc_bimc",.id=11,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_mas_gnoc_bimc_links,.mas_rpm_id=144,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_oxili",.id=12,.channels=1,.buswidth=4,.num_links=3,.links=sdm660_mas_oxili_links,.mas_rpm_id=6,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_mnoc_bimc",.id=13,.channels=1,.buswidth=4,.num_links=3,.links=sdm660_mas_mnoc_bimc_links,.mas_rpm_id=2,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_snoc_bimc",.id=14,.channels=1,.buswidth=4,.num_links=2,.links=sdm660_mas_snoc_bimc_links,.mas_rpm_id=3,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_pimem",.id=15,.channels=1,.buswidth=4,.num_links=2,.links=sdm660_mas_pimem_links,.mas_rpm_id=113,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_snoc_cnoc",.id=16,.channels=1,.buswidth=8,.num_links=33,.links=sdm660_mas_snoc_cnoc_links,.mas_rpm_id=52,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_qdss_dap",.id=17,.channels=1,.buswidth=8,.num_links=34,.links=sdm660_mas_qdss_dap_links,.mas_rpm_id=49,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_apss_proc",.id=18,.channels=1,.buswidth=16,.num_links=2,.links=sdm660_mas_apss_proc_links,.mas_rpm_id=0,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_cnoc_mnoc_mmss_cfg",.id=19,.channels=1,.buswidth=8,.num_links=12,.links=sdm660_mas_cnoc_mnoc_mmss_cfg_links,.mas_rpm_id=4,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_cnoc_mnoc_cfg",.id=20,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_mas_cnoc_mnoc_cfg_links,.mas_rpm_id=5,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_cpp",.id=21,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_mas_cpp_links,.mas_rpm_id=115,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_jpeg",.id=22,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_mas_jpeg_links,.mas_rpm_id=7,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_mdp_p0",.id=23,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_mas_mdp_p0_links,.mas_rpm_id=8,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=50},
	{.name="mas_mdp_p1",.id=24,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_mas_mdp_p1_links,.mas_rpm_id=61,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=50},
	{.name="mas_venus",.id=25,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_mas_venus_links,.mas_rpm_id=9,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_vfe",.id=26,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_mas_vfe_links,.mas_rpm_id=11,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_qdss_etr",.id=27,.channels=1,.buswidth=8,.num_links=4,.links=sdm660_mas_qdss_etr_links,.mas_rpm_id=31,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_qdss_bam",.id=28,.channels=1,.buswidth=4,.num_links=4,.links=sdm660_mas_qdss_bam_links,.mas_rpm_id=19,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_snoc_cfg",.id=29,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_mas_snoc_cfg_links,.mas_rpm_id=20,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_bimc_snoc",.id=30,.channels=1,.buswidth=8,.num_links=9,.links=sdm660_mas_bimc_snoc_links,.mas_rpm_id=21,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_gnoc_snoc",.id=32,.channels=1,.buswidth=8,.num_links=9,.links=sdm660_mas_gnoc_snoc_links,.mas_rpm_id=150,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="mas_a2noc_snoc",.id=31,.channels=1,.buswidth=16,.num_links=10,.links=sdm660_mas_a2noc_snoc_links,.mas_rpm_id=112,.slv_rpm_id=-1,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_a2noc_snoc",.id=33,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_slv_a2noc_snoc_links,.mas_rpm_id=-1,.slv_rpm_id=143,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_ebi",.id=34,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=0,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_hmss_l3",.id=35,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=160,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_bimc_snoc",.id=36,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_slv_bimc_snoc_links,.mas_rpm_id=-1,.slv_rpm_id=2,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_cnoc_a2noc",.id=37,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_slv_cnoc_a2noc_links,.mas_rpm_id=-1,.slv_rpm_id=208,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_mpm",.id=38,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=62,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_pmic_arb",.id=39,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=59,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_tlmm_north",.id=40,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=214,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_tcsr",.id=41,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=50,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_pimem_cfg",.id=42,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=167,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_imem_cfg",.id=43,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=54,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_message_ram",.id=44,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=55,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_glm",.id=45,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=209,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_bimc_cfg",.id=46,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=56,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_prng",.id=47,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=44,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_spdm",.id=48,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=60,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_qdss_cfg",.id=49,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=63,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_cnoc_mnoc_cfg",.id=50,.channels=1,.buswidth=4,.num_links=1,.links=sdm660_slv_cnoc_mnoc_cfg_links,.mas_rpm_id=-1,.slv_rpm_id=66,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_snoc_cfg",.id=51,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=70,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_qm_cfg",.id=52,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=212,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_clk_ctl",.id=53,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=47,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_mss_cfg",.id=54,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=48,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_tlmm_south",.id=55,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=217,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_ufs_cfg",.id=56,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=92,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_a2noc_cfg",.id=57,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=150,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_a2noc_smmu_cfg",.id=58,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=152,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_gpuss_cfg",.id=59,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=11,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_ahb2phy",.id=60,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=163,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_blsp_1",.id=61,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=39,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_sdcc_1",.id=62,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=31,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_sdcc_2",.id=63,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=33,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_tlmm_center",.id=64,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=218,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_blsp_2",.id=65,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=37,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_pdm",.id=66,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=41,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_cnoc_mnoc_mmss_cfg",.id=67,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_slv_cnoc_mnoc_mmss_cfg_links,.mas_rpm_id=-1,.slv_rpm_id=58,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_usb_hs",.id=68,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=40,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_usb3_0",.id=69,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=22,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_srvc_cnoc",.id=70,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=76,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_gnoc_bimc",.id=71,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_slv_gnoc_bimc_links,.mas_rpm_id=-1,.slv_rpm_id=210,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_gnoc_snoc",.id=72,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_slv_gnoc_snoc_links,.mas_rpm_id=-1,.slv_rpm_id=211,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_camera_cfg",.id=73,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=3,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_camera_throttle_cfg",.id=74,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=154,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_misc_cfg",.id=75,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=8,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_venus_throttle_cfg",.id=76,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=178,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_venus_cfg",.id=77,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=10,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_mmss_clk_xpu_cfg",.id=78,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=13,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_mmss_clk_cfg",.id=79,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=12,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_mnoc_mpu_cfg",.id=80,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=14,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_display_cfg",.id=81,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=4,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_csi_phy_cfg",.id=82,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=224,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_display_throttle_cfg",.id=83,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=156,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_smmu_cfg",.id=84,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=205,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_mnoc_bimc",.id=85,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_slv_mnoc_bimc_links,.mas_rpm_id=-1,.slv_rpm_id=16,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_srvc_mnoc",.id=86,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=17,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_hmss",.id=87,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=20,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_lpass",.id=88,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=21,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_wlan",.id=89,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=206,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_cdsp",.id=90,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=221,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_ipa",.id=91,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=183,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_snoc_bimc",.id=92,.channels=1,.buswidth=16,.num_links=1,.links=sdm660_slv_snoc_bimc_links,.mas_rpm_id=-1,.slv_rpm_id=24,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_snoc_cnoc",.id=93,.channels=1,.buswidth=8,.num_links=1,.links=sdm660_slv_snoc_cnoc_links,.mas_rpm_id=-1,.slv_rpm_id=25,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_imem",.id=94,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=26,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_pimem",.id=95,.channels=1,.buswidth=8,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=166,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_qdss_stm",.id=96,.channels=1,.buswidth=4,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=30,.ab_coeff=0,.ib_coeff=0},
	{.name="slv_srvc_snoc",.id=97,.channels=1,.buswidth=16,.num_links=0,.links=NULL,.mas_rpm_id=-1,.slv_rpm_id=29,.ab_coeff=0,.ib_coeff=0},
};

static const qcom_icc_rpm_node*const sdm660_a2noc_nodes[11]={&sdm660_nodes[0],&sdm660_nodes[1],&sdm660_nodes[2],&sdm660_nodes[3],&sdm660_nodes[4],&sdm660_nodes[5],&sdm660_nodes[6],&sdm660_nodes[7],&sdm660_nodes[8],&sdm660_nodes[9],&sdm660_nodes[32]};
static const qcom_icc_rpm_node*const sdm660_bimc_nodes[8]={&sdm660_nodes[10],&sdm660_nodes[11],&sdm660_nodes[12],&sdm660_nodes[13],&sdm660_nodes[14],&sdm660_nodes[33],&sdm660_nodes[34],&sdm660_nodes[35]};
static const qcom_icc_rpm_node*const sdm660_cnoc_nodes[36]={&sdm660_nodes[15],&sdm660_nodes[16],&sdm660_nodes[36],&sdm660_nodes[37],&sdm660_nodes[38],&sdm660_nodes[39],&sdm660_nodes[40],&sdm660_nodes[41],&sdm660_nodes[42],&sdm660_nodes[43],&sdm660_nodes[44],&sdm660_nodes[45],&sdm660_nodes[46],&sdm660_nodes[47],&sdm660_nodes[48],&sdm660_nodes[49],&sdm660_nodes[50],&sdm660_nodes[51],&sdm660_nodes[52],&sdm660_nodes[53],&sdm660_nodes[54],&sdm660_nodes[55],&sdm660_nodes[56],&sdm660_nodes[57],&sdm660_nodes[58],&sdm660_nodes[59],&sdm660_nodes[60],&sdm660_nodes[61],&sdm660_nodes[62],&sdm660_nodes[63],&sdm660_nodes[64],&sdm660_nodes[65],&sdm660_nodes[66],&sdm660_nodes[67],&sdm660_nodes[68],&sdm660_nodes[69]};
static const qcom_icc_rpm_node*const sdm660_gnoc_nodes[3]={&sdm660_nodes[17],&sdm660_nodes[70],&sdm660_nodes[71]};
static const qcom_icc_rpm_node*const sdm660_mnoc_nodes[22]={&sdm660_nodes[20],&sdm660_nodes[21],&sdm660_nodes[22],&sdm660_nodes[23],&sdm660_nodes[24],&sdm660_nodes[25],&sdm660_nodes[84],&sdm660_nodes[18],&sdm660_nodes[19],&sdm660_nodes[72],&sdm660_nodes[73],&sdm660_nodes[74],&sdm660_nodes[75],&sdm660_nodes[76],&sdm660_nodes[77],&sdm660_nodes[78],&sdm660_nodes[79],&sdm660_nodes[80],&sdm660_nodes[81],&sdm660_nodes[82],&sdm660_nodes[83],&sdm660_nodes[85]};
static const qcom_icc_rpm_node*const sdm660_snoc_nodes[17]={&sdm660_nodes[26],&sdm660_nodes[27],&sdm660_nodes[28],&sdm660_nodes[29],&sdm660_nodes[31],&sdm660_nodes[30],&sdm660_nodes[86],&sdm660_nodes[87],&sdm660_nodes[88],&sdm660_nodes[89],&sdm660_nodes[90],&sdm660_nodes[91],&sdm660_nodes[92],&sdm660_nodes[93],&sdm660_nodes[94],&sdm660_nodes[95],&sdm660_nodes[96]};

static const qcom_icc_rpm_clk sdm660_aggre2_clk={QCOM_RPM_CLK_AGGR,2,false};
static const qcom_icc_rpm_clk sdm660_bimc_clk={QCOM_RPM_CLK_MEM,0,false};
static const qcom_icc_rpm_clk sdm660_bus_1_clk={QCOM_RPM_CLK_BUS,1,false};
static const qcom_icc_rpm_clk sdm660_bus_2_clk={QCOM_RPM_CLK_BUS,2,false};
static const qcom_icc_rpm_clk sdm660_mmaxi_0_clk={QCOM_RPM_CLK_MMAXI,0,false};

static const qcom_icc_rpm_desc sdm660_a2noc={
	.compatible="qcom,sdm660-a2noc",
	.nodes=sdm660_a2noc_nodes,
	.num_nodes=ARRAY_SIZE(sdm660_a2noc_nodes),
	.bus_clk=&sdm660_aggre2_clk,
	.ab_coeff=0,.ib_coeff=0,.keep_alive=false,
};
static const qcom_icc_rpm_desc sdm660_bimc={
	.compatible="qcom,sdm660-bimc",
	.nodes=sdm660_bimc_nodes,
	.num_nodes=ARRAY_SIZE(sdm660_bimc_nodes),
	.bus_clk=&sdm660_bimc_clk,
	.ab_coeff=153,.ib_coeff=0,.keep_alive=false,
};
static const qcom_icc_rpm_desc sdm660_cnoc={
	.compatible="qcom,sdm660-cnoc",
	.nodes=sdm660_cnoc_nodes,
	.num_nodes=ARRAY_SIZE(sdm660_cnoc_nodes),
	.bus_clk=&sdm660_bus_2_clk,
	.ab_coeff=0,.ib_coeff=0,.keep_alive=false,
};
static const qcom_icc_rpm_desc sdm660_gnoc={
	.compatible="qcom,sdm660-gnoc",
	.nodes=sdm660_gnoc_nodes,
	.num_nodes=ARRAY_SIZE(sdm660_gnoc_nodes),
	.bus_clk=NULL,
	.ab_coeff=0,.ib_coeff=0,.keep_alive=false,
};
static const qcom_icc_rpm_desc sdm660_mnoc={
	.compatible="qcom,sdm660-mnoc",
	.nodes=sdm660_mnoc_nodes,
	.num_nodes=ARRAY_SIZE(sdm660_mnoc_nodes),
	.bus_clk=&sdm660_mmaxi_0_clk,
	.ab_coeff=153,.ib_coeff=0,.keep_alive=false,
};
static const qcom_icc_rpm_desc sdm660_snoc={
	.compatible="qcom,sdm660-snoc",
	.nodes=sdm660_snoc_nodes,
	.num_nodes=ARRAY_SIZE(sdm660_snoc_nodes),
	.bus_clk=&sdm660_bus_1_clk,
	.ab_coeff=0,.ib_coeff=0,.keep_alive=false,
};

static const qcom_icc_rpm_desc*const sdm660_icc_rpm_descs[]={
	&sdm660_a2noc,
	&sdm660_bimc,
	&sdm660_cnoc,
	&sdm660_gnoc,
	&sdm660_mnoc,
	&sdm660_snoc,
};

#endif
