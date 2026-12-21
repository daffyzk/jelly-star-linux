/* SPDX-License-Identifier: GPL-2.0 */
#ifndef JELLY_CAM_CSI_H
#define JELLY_CAM_CSI_H

#include <linux/types.h>

enum CSI_PORT {
	CSI_PORT_0 = 0,
	CSI_PORT_1,
	CSI_PORT_2,
	CSI_PORT_3,
	CSI_PORT_4,
	CSI_PORT_5,
	CSI_PORT_0A,
	CSI_PORT_0B,
	CSI_PORT_1A,
	CSI_PORT_1B,
	CSI_PORT_2A,
	CSI_PORT_2B,
	CSI_PORT_3A,
	CSI_PORT_3B,
	CSI_PORT_4A,
	CSI_PORT_4B,
	CSI_PORT_5A,
	CSI_PORT_5B,
	CSI_PORT_MAX_NUM,
};

enum { SENINF_1, SENINF_2, SENINF_3, SENINF_4, SENINF_5, SENINF_6,
       SENINF_7, SENINF_8, SENINF_NUM };
enum { SENINF_MUX1, SENINF_MUX_NUM = 10 };

/* 273 mhz seninf clock values */
#define SENINF_DPHY_SETTLE_DELAY_DT	0x10
#define SENINF_CPHY_SETTLE_DELAY_DT	0x10
#define SENINF_SETTLE_DELAY_CK		0x11
#define SENINF_HS_TRAIL_PARAMETER	0x34

struct seninf_ctx {
	struct device *dev;
	int port, portNum, portA, portB, is_4d1c, seninfIdx;
	int is_cphy, num_data_lanes, bit_depth;
	u64 mipi_pixel_rate;
	int dphy_settle_delay_dt, cphy_settle_delay_dt, settle_delay_ck;
	int hs_trail_parameter;
	void __iomem *reg_ana_csi_rx[CSI_PORT_MAX_NUM];
	void __iomem *reg_ana_dphy_top[CSI_PORT_MAX_NUM];
	void __iomem *reg_ana_cphy_top[CSI_PORT_MAX_NUM];
	void __iomem *reg_if_top;
	void __iomem *reg_if_ctrl[SENINF_NUM];
	void __iomem *reg_if_tg[SENINF_NUM];
	void __iomem *reg_if_csi2[SENINF_NUM];
	void __iomem *reg_if_mux[SENINF_MUX_NUM];
	void __iomem *reg_if_cam_mux;
};

int mtk_cam_seninf_init_iomem(struct seninf_ctx *ctx, void __iomem *if_base,
			      void __iomem *ana_base);
int mtk_cam_seninf_init_port(struct seninf_ctx *ctx, int port);
int mtk_cam_seninf_set_csi_mipi(struct seninf_ctx *ctx);
int mtk_cam_seninf_poweroff(struct seninf_ctx *ctx);

#endif
