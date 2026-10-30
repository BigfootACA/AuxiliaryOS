/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/sensors/thermal.h>
#include<kernel/core/initdata.h>

static const thermal_unavailable_provider qmi_sensors={
	.compatible="qcom,qmi-sensors",
	.reason="unavailable: remote provider not implemented",
};
INITDATA(qmi_sensors,INITDATA_THERMAL_UNAVAILABLE,&qmi_sensors);
