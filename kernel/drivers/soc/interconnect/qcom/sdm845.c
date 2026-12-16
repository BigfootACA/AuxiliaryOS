/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/soc/qcom/icc-rpmh.h>

#include "sdm845-data.h"
#include "msm-bus.h"

static const qcom_icc_legacy_route sdm845_legacy_paths[]={
	{"mas-qhm-qup1","slv-ebi","mas-qhm-qup1","slv-qhs-qupv3-south","qup-core"},
	{"mas-qhm-qup1","slv-ebi","mas-acm-l3","slv-qhs-qupv3-south","qup-config"},
	{"mas-qhm-qup1","slv-ebi","mas-qhm-qup1","slv-ebi","qup-memory"},
	{"mas-qhm-qup2","slv-ebi","mas-qhm-qup2","slv-qhs-qupv3-north","qup-core"},
	{"mas-qhm-qup2","slv-ebi","mas-acm-l3","slv-qhs-qupv3-north","qup-config"},
	{"mas-qhm-qup2","slv-ebi","mas-qhm-qup2","slv-ebi","qup-memory"},
	{"mas-qxm-gpu","slv-ebi","mas-qxm-gpu","slv-ebi","gpu-memory"},
	/* qcom,msm-vidc bus children venus-ddr (63/512) and cnoc (1/596) */
	{"mas-qxm-venus0","slv-ebi","mas-qxm-venus0","slv-ebi","video-mem"},
	{"mas-acm-l3","slv-qhs-venus-cfg","mas-acm-l3","slv-qhs-venus-cfg","cpu-cfg"},
};

const qcom_icc_legacy_config qcom_sdm845_legacy={
	.soc="qcom,sdm845",
	.paths=sdm845_legacy_paths,
	.num_paths=ARRAY_SIZE(sdm845_legacy_paths),
	.templates=qnoc_of_match,
};

static int sdm845_legacy_probe(device*dev){
	return qcom_icc_legacy_probe(dev,&qcom_sdm845_legacy);
}

static of_match sdm845_legacy_match[]={
	{"qcom,msm-bus-device",NULL},
	{NULL,NULL},
};

static driver sdm845_legacy_driver={
	.id="qnoc-sdm845-legacy",
	.name="Qualcomm SDM845 legacy interconnect",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_icc_legacy_provider),
	.of=sdm845_legacy_match,
	.probe=sdm845_legacy_probe,
	.remove=qcom_icc_legacy_remove,
};

REGISTER_DRIVER(sdm845_legacy_driver);

static driver qnoc_sdm845_driver={
	.id="qnoc-sdm845",
	.name="Qualcomm SDM845 RPMh Interconnect",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_icc_provider),
	.of=qnoc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
	.probe=qcom_icc_rpmh_probe,
	.remove=qcom_icc_rpmh_remove,
};

REGISTER_DRIVER(qnoc_sdm845_driver);
