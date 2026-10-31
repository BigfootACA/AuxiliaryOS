/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"profile-sdm660.h"

const of_match qcom_rpm_clock_of_match[]={
	{"qcom,rpmcc-sdm660",&qcom_rpm_clock_sdm660_profiles},
	{"qcom,rpmcc",&qcom_rpm_clock_sdm660_profiles},
	{NULL,NULL},
};

static driver qcom_rpm_clock_driver={
	.id="qcom-rpm-clock",
	.name="Qualcomm RPM clocks",
	.type=DRIVER_CLOCK,
	.data_size=sizeof(qcom_rpm_clock_data),
	.probe=qcom_rpm_clock_probe,
	.remove=qcom_rpm_clock_remove,
	.of=(of_match*)qcom_rpm_clock_of_match,
};

REGISTER_DRIVER(qcom_rpm_clock_driver);
