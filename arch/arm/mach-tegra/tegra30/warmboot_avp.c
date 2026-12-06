// SPDX-License-Identifier: GPL-2.0+
/*
 * Tegra30 LP0 exit code. The boot ROM restores SDRAM from the PMC scratch
 * registers, copies this code to NV_WB_RUN_ADDRESS (IRAM) and runs it on the
 * AVP. It brings PLLP up, powers and clocks CPU0 of the G cluster and lets it
 * start at the kernel's resume address in PMC_SCRATCH41, then halts the AVP.
 *
 * Based on NVIDIA's L4T R16 U-Boot (tegra3/warmboot_avp.c). Changes: G cluster
 * only (mainline Linux does not use the LP cluster), no eMMC boot partition
 * write-protection step (it accessed the Tegra20 SDMMC4 address).
 *
 * This code runs from IRAM without a usable stack layout guarantee: no calls,
 * no switch statements, no globals.
 *
 * (C) Copyright 2010 - 2012
 * NVIDIA Corporation <www.nvidia.com>
 */

#include <config.h>
#include <asm/io.h>
#include <asm/arch/clock.h>
#include <asm/arch/flow.h>
#include <asm/arch/tegra.h>
#include <asm/arch-tegra/ap.h>
#include <asm/arch-tegra/apb_misc.h>
#include <asm/arch-tegra/clk_rst.h>
#include <asm/arch-tegra/pmc.h>
#include <asm/arch-tegra/warmboot.h>
#include "../cpu.h"
#include "warmboot_avp.h"

void wb_start(void)
{
	struct apb_misc_pp_ctlr *apb_misc =
				(struct apb_misc_pp_ctlr *)NV_PA_APB_MISC_BASE;
	struct pmc_ctlr *pmc = (struct pmc_ctlr *)NV_PA_PMC_BASE;
	struct flow_ctlr *flow = (struct flow_ctlr *)NV_PA_FLOW_BASE;
	struct clk_rst_ctlr *clkrst =
			(struct clk_rst_ctlr *)NV_PA_CLK_RST_BASE;
	struct clk_pll *pllp = &clkrst->crc_pll[CLOCK_ID_PERIPH];
	struct clk_pll *pllu = &clkrst->crc_pll[CLOCK_ID_USB];
	u32 reg, saved_reg, osc;
	u32 divm, divn, cpcon, lfcon, base, misc;

	/* enable JTAG & TBE */
	writel(CFG_CTL_TBE | CFG_CTL_JTAG, &apb_misc->cfg_ctl);

	/* Are we running where we're supposed to be? */
	asm volatile (
		"adr	%0, wb_start;"	/* reg: wb_start address */
		: "=r"(reg)		/* output */
					/* no input, no clobber list */
	);

	if (reg != NV_WB_RUN_ADDRESS)
		goto do_reset;

	/* Are we running with AVP? */
	if (readl(NV_PA_PG_UP_BASE + PG_UP_TAG_0) != PG_UP_TAG_AVP)
		goto do_reset;

	/* Run SCLK from CLK_M while PLLP is reprogrammed */
	saved_reg = readl(&clkrst->crc_sclk_brst_pol);
	writel(SCLK_SYS_STATE_RUN_SHIFTED, &clkrst->crc_sclk_brst_pol);

	/* PLLP outputs for 408 MHz operation */
	writel(PLLP_408_OUTA, &pllp->pll_out[0]);
	writel(PLLP_408_OUTB, &pllp->pll_out[1]);

	/* Oscillator drive strength */
	reg = readl(&clkrst->crc_osc_ctrl);
	reg &= ~(OSC_CTRL_XOE | OSC_CTRL_XOFS_MASK);
	reg |= OSC_CTRL_XOE | OSC_CTRL_XOFS_4;
	writel(reg, &clkrst->crc_osc_ctrl);

	writel(PLLP_MISC_CPCON_8 | PLLP_MISC_LOCK_ENABLE, &pllp->pll_misc);

	osc = readl(&clkrst->crc_osc_ctrl) >> OSC_CTRL_OSC_FREQ_SHIFT;

	/* PLLP = 408 MHz (no switch: it would build a table) */
	if (osc == OSC_FREQ_OSC12 || osc == OSC_FREQ_OSC48) {
		divm = 0x0c;
		divn = 0x198;
	} else if (osc == OSC_FREQ_OSC16P8) {
		divm = 0x0e;
		divn = 0x154;
	} else if (osc == OSC_FREQ_OSC19P2 || osc == OSC_FREQ_OSC38P4) {
		divm = 0x10;
		divn = 0x154;
	} else if (osc == OSC_FREQ_OSC26) {
		divm = 0x1a;
		divn = 0x198;
	} else {
		/* 13 MHz, also for unused codes */
		divm = 0x0d;
		divn = 0x198;
	}

	writel((divm << PLLP_BASE_DIVM_SHIFT) | (divn << PLLP_BASE_DIVN_SHIFT) |
	       PLLP_BASE_OVRRIDE | PLLP_BASE_ENABLE, &pllp->pll_base);

	while (!(readl(&pllp->pll_base) & PLLP_BASE_LOCK))
		;

	/* 250 us after lock for the PLL to settle */
	writel(EVENT_ZERO_VAL_250 | EVENT_USEC | EVENT_MODE_STOP,
	       &flow->halt_cop_events);

	writel(saved_reg, &clkrst->crc_sclk_brst_pol);

	/* PPSB_STOPCLK lets SCLK run at higher frequencies */
	setbits_le32(&clkrst->crc_misc_clk_enb, MISC_CLK_ENB_EN_PPSB_STOPCLK);
	setbits_le32(AHB_ARBITRATION_XBAR_CTRL,
		     ARBITRATION_XBAR_CTRL_PPSB_ENABLE);

	/* Assert CoreSight reset */
	writel(SWR_CSITE_RST, &clkrst->crc_rst_dev_ex[TEGRA_DEV_U].set);

	/* Halt all G CPUs at the flow controller */
	writel(EVENT_MODE_STOP, &flow->halt_cpu_events);
	writel(EVENT_MODE_STOP, &flow->halt_cpu1_events);
	writel(EVENT_MODE_STOP, &flow->halt_cpu2_events);
	writel(EVENT_MODE_STOP, &flow->halt_cpu3_events);

	/* Hold all CPUs in reset */
	writel(CPU_CMPLX_CPURESET(0) | CPU_CMPLX_CPURESET(1) |
	       CPU_CMPLX_CPURESET(2) | CPU_CMPLX_CPURESET(3) |
	       CPU_CMPLX_DERESET(0) | CPU_CMPLX_DERESET(1) |
	       CPU_CMPLX_DERESET(2) | CPU_CMPLX_DERESET(3) |
	       CPU_CMPLX_DBGRESET(0) | CPU_CMPLX_DBGRESET(1) |
	       CPU_CMPLX_DBGRESET(2) | CPU_CMPLX_DBGRESET(3),
	       &clkrst->crc_cpu_cmplx_set);

	/* Assert CPU complex reset */
	setbits_le32(&clkrst->crc_rst_dev[TEGRA_DEV_L], CPU_RST);

	writel(SUPER_CDIV_ENB, &clkrst->crc_super_cclk_div);

	/* Stop the clock to all CPUs */
	writel(CPU_CMPLX_CLK_STP(0) | CPU_CMPLX_CLK_STP(1) |
	       CPU_CMPLX_CLK_STP(2) | CPU_CMPLX_CLK_STP(3),
	       &clkrst->crc_clk_cpu_cmplx_set);

	/* Hold the resets for at least 2 us */
	reg = readl(TIMER_USEC_CNTR);
	while ((int)(readl(TIMER_USEC_CNTR) - reg) < 3)
		;

	writel(CLK_ENB_CSITE, &clkrst->crc_clk_enb_ex[TEGRA_DEV_U].set);

	/* De-assert CoreSight reset, unlock debugger access */
	writel(SWR_CSITE_RST, &clkrst->crc_rst_dev_ex[TEGRA_DEV_U].clr);
	writel(CORESIGHT_UNLOCK, CSITE_CPU_DBG0_LAR);

	/* PLLU (USB) */
	if (osc == OSC_FREQ_OSC12 || osc == OSC_FREQ_OSC48) {
		divm = 0x0c;
		divn = 0x3c0;
		cpcon = 0x0c;
		lfcon = 0x01;
	} else if (osc == OSC_FREQ_OSC16P8) {
		divm = 0x07;
		divn = 0x190;
		cpcon = 0x05;
		lfcon = 0x00;
	} else if (osc == OSC_FREQ_OSC19P2 || osc == OSC_FREQ_OSC38P4) {
		divm = 0x04;
		divn = 0xc8;
		cpcon = 0x03;
		lfcon = 0x00;
	} else if (osc == OSC_FREQ_OSC26) {
		divm = 0x1a;
		divn = 0x3c0;
		cpcon = 0x0c;
		lfcon = 0x01;
	} else {
		divm = 0x0d;
		divn = 0x3c0;
		cpcon = 0x0c;
		lfcon = 0x01;
	}

	base = PLLU_BYPASS | (divn << PLLU_BASE_DIVN_SHIFT) |
	       (divm << PLLU_BASE_DIVM_SHIFT);
	writel(base, &pllu->pll_base);
	misc = (cpcon << PLLU_MISC_CPCON_SHIFT) |
	       (lfcon << PLLU_MISC_LFCON_SHIFT);
	writel(misc, &pllu->pll_misc);

	base &= ~PLLU_BYPASS;
	base |= PLLU_ENABLE;
	writel(base, &pllu->pll_base);
	misc |= PLLU_LOCK_ENABLE;
	writel(misc, &pllu->pll_misc);

	/* CPU reset vector: the kernel's resume address in SCRATCH41 */
	writel(readl(&pmc->pmc_scratch41), EXCEP_VECTOR_CPU_RESET_VECTOR);

	/* CPU clock from PLLP, enable CPU0 and the CPU complex clocks */
	writel(CCLK_PLLP_BURST_POLICY, &clkrst->crc_cclk_brst_pol);
	writel(CPU_CMPLX_CLK_STP(0), &clkrst->crc_clk_cpu_cmplx_clr);
	writel(CLK_ENB_CPU, &clkrst->crc_clk_enb_ex[TEGRA_DEV_L].set);

	/* MSELECT from PLLP, clocked and out of reset */
	writel(MSELECT_CLK_SRC_PLLP, &clkrst->crc_clk_src_vw[1]);
	writel(CLK_ENB_MSELECT, &clkrst->crc_clk_enb_ex_vw[TEGRA_DEV_V].set);
	writel(SWR_MSELECT_RST, &clkrst->crc_rst_dev_ex_vw[TEGRA_DEV_V].clr);

	/* Power up the CPU0 partition if needed and remove its clamps */
	if (!(readl(&pmc->pmc_pwrgate_status) & PWRGATE_STATUS_CPU))
		writel(PWRGATE_TOGGLE_START | PWRGATE_TOGGLE_PARTID_CPU,
		       &pmc->pmc_pwrgate_toggle);

	while (!(readl(&pmc->pmc_pwrgate_status) & PWRGATE_STATUS_CPU))
		;

	writel(REMOVE_CLAMPING_CPU, &pmc->pmc_remove_clamping);

	/* 20 ms for the I/O signals to settle */
	writel(EVENT_ZERO_VAL_20 | EVENT_MSEC | EVENT_MODE_STOP,
	       &flow->halt_cop_events);

	/* Take CPU0 out of reset */
	writel(CPU_CMPLX_CPURESET(0) | CPU_CMPLX_DERESET(0) |
	       CPU_CMPLX_DBGRESET(0), &clkrst->crc_cpu_cmplx_clr);

	/* De-assert CPU complex reset */
	writel(CPU_RST, &clkrst->crc_rst_dev_ex[TEGRA_DEV_L].clr);

	/* Unhalt CPU0 at the flow controller */
	writel(0, &flow->halt_cpu_events);

	/* Done: halt the AVP */
	while (1)
		writel(EVENT_MODE_STOP | EVENT_JTAG, &flow->halt_cop_events);

do_reset:
	/* Something is wrong: reset the chip for a cold boot */
	while (1)
		writel(SWR_TRIG_SYS_RST, &clkrst->crc_rst_dev[TEGRA_DEV_L]);
}

/*
 * wb_end() is a dummy function, and must be directly following wb_start(),
 * and is used to calculate the size of wb_start().
 */
void wb_end(void)
{
}
