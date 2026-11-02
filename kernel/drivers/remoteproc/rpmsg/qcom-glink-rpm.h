#ifndef _QCOM_GLINK_RPM_PRIVATE_H
#define _QCOM_GLINK_RPM_PRIVATE_H

#include<kernel/soc/qcom/glink.h>

typedef struct glink_rpm_pipe{
	qcom_glink_pipe native;
	uint8_t*tail;
	uint8_t*head;
	uint8_t*fifo;
}glink_rpm_pipe;

extern int qcom_glink_rpm_parse_toc(
	void*memory,size_t size,glink_rpm_pipe*rx,glink_rpm_pipe*tx
);

#endif
