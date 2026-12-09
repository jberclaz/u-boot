/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * (C) Copyright 2010 - 2012
 * NVIDIA Corporation <www.nvidia.com>
 */

#ifndef _TEGRA30_WARMBOOT_AVP_H_
#define _TEGRA30_WARMBOOT_AVP_H_

#define TEGRA_DEV_L			0
#define TEGRA_DEV_H			1
#define TEGRA_DEV_U			2
#define TEGRA_DEV_V			0

#define TIMER_USEC_CNTR			(NV_PA_TMRUS_BASE + 0)

#define AHB_ARBITRATION_XBAR_CTRL	(0x6000c000 + 0xe0)
#define  ARBITRATION_XBAR_CTRL_PPSB_ENABLE	BIT(2)

#define CFG_CTL_TBE			BIT(7)
#define CFG_CTL_JTAG			BIT(6)

#define CPU_RST				BIT(0)
#define CLK_ENB_CPU			BIT(0)
#define SWR_TRIG_SYS_RST		BIT(2)
#define SWR_CSITE_RST			BIT(9)
#define CLK_ENB_CSITE			BIT(9)
#define SWR_MSELECT_RST			BIT(3)
#define CLK_ENB_MSELECT			BIT(3)
#define MSELECT_CLK_SRC_PLLP		(0 << 30)

#define PWRGATE_STATUS_CPU		BIT(0)
#define PWRGATE_TOGGLE_PARTID_CPU	(0 << 0)
#define REMOVE_CLAMPING_CPU		BIT(0)

#define CPU_CMPLX_CPURESET(n)		BIT(n)
#define CPU_CMPLX_DERESET(n)		BIT(4 + (n))
#define CPU_CMPLX_DBGRESET(n)		BIT(12 + (n))
#define CPU_CMPLX_CLK_STP(n)		BIT(8 + (n))

#define SUPER_CDIV_ENB			BIT(31)
#define CCLK_PLLP_BURST_POLICY		0x20004444

#define SCLK_SYS_STATE_RUN_SHIFTED	(2 << 28)	/* SWAKE sources: CLK_M */

#define MISC_CLK_ENB_EN_PPSB_STOPCLK	BIT(0)

#define OSC_CTRL_XOE			BIT(0)
#define OSC_CTRL_XOFS_MASK		(0x3f << 4)
#define OSC_CTRL_XOFS_4			(0x4 << 4)
#define OSC_CTRL_OSC_FREQ_SHIFT		28
#define OSC_FREQ_OSC13			0
#define OSC_FREQ_OSC16P8		1
#define OSC_FREQ_OSC19P2		4
#define OSC_FREQ_OSC38P4		5
#define OSC_FREQ_OSC12			8
#define OSC_FREQ_OSC48			9
#define OSC_FREQ_OSC26			12

/* PLLP outputs for 408 MHz: OUT1 9.6 MHz, OUT2 48 MHz, OUT3/OUT4 102 MHz */
#define PLLP_OUT_RSTN			BIT(0)
#define PLLP_OUT_CLKEN			BIT(1)
#define PLLP_OUT_OVRRIDE		BIT(2)
#define PLLP_OUT(ratio)			(((ratio) << 8) | PLLP_OUT_OVRRIDE | \
					 PLLP_OUT_CLKEN | PLLP_OUT_RSTN)
#define PLLP_408_OUTA			((PLLP_OUT(15) << 16) | PLLP_OUT(83))
#define PLLP_408_OUTB			((PLLP_OUT(6) << 16) | PLLP_OUT(6))

#define PLLP_MISC_CPCON_8		(8 << 8)
#define PLLP_MISC_LOCK_ENABLE		BIT(18)
#define PLLP_BASE_DIVM_SHIFT		0
#define PLLP_BASE_DIVN_SHIFT		8
#define PLLP_BASE_LOCK			BIT(27)
#define PLLP_BASE_OVRRIDE		BIT(28)
#define PLLP_BASE_ENABLE		BIT(30)

#define PLLU_BYPASS			BIT(31)
#define PLLU_ENABLE			BIT(30)
#define PLLU_LOCK_ENABLE		BIT(22)
#define PLLU_BASE_DIVM_SHIFT		0
#define PLLU_BASE_DIVN_SHIFT		8
#define PLLU_MISC_LFCON_SHIFT		4
#define PLLU_MISC_CPCON_SHIFT		8

#define EVENT_ZERO_VAL_20		(20 << 0)
#define EVENT_ZERO_VAL_250		(250 << 0)
#define EVENT_MSEC			BIT(24)
#define EVENT_USEC			BIT(25)
#define EVENT_JTAG			BIT(28)
#define EVENT_MODE_STOP			(2 << 29)

#endif
