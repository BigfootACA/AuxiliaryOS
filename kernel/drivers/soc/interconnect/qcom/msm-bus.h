/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef QCOM_MSM_BUS_H
#define QCOM_MSM_BUS_H
#include<kernel/soc/qcom/icc-rpmh.h>

typedef struct qcom_icc_legacy_route{
	const char*master,*slave,*source,*destination,*name;
}qcom_icc_legacy_route;

typedef struct qcom_icc_legacy_config{
	const char*soc;
	const qcom_icc_legacy_route*paths;
	size_t num_paths;
	const of_match*templates;
}qcom_icc_legacy_config;

typedef struct qcom_icc_legacy_provider{
	qcom_icc_provider core;
	qcom_icc_desc desc;
	qcom_icc_legacy_path*paths;
	qcom_icc_id_map*ids;
	qcom_icc_node**nodes;
	qcom_icc_bcm**bcms;
}qcom_icc_legacy_provider;

extern const qcom_icc_legacy_config qcom_sdm845_legacy;

extern int qcom_icc_legacy_parse(device*dev,qcom_icc_legacy_provider*provider,const qcom_icc_legacy_config*config);
extern void qcom_icc_legacy_free(qcom_icc_legacy_provider*provider);
extern int qcom_icc_legacy_probe(device*dev,const qcom_icc_legacy_config*config);
extern int qcom_icc_legacy_remove(device*dev);
#endif
