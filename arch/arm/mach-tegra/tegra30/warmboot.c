// SPDX-License-Identifier: GPL-2.0+
/*
 * Tegra30 LP0 support: save the SDRAM parameters the boot ROM needs on LP0
 * exit into the PMC scratch registers, and build the warm boot image (header,
 * encryption and signing) the boot ROM runs on LP0 exit.
 *
 * The image preparation is a copy of the Tegra20 code, kept separate so that
 * Tegra20 is not affected. Unlike the Tegra20 code, it copies the code behind
 * the header before encrypting, see warmboot_prepare_code().
 *
 * The field tables come from NVIDIA's L4T R16 U-Boot (tegra3/warmboot.c).
 * Fix: scratch30 emc_dli_trim_txdqs[0] goes to bits 21:15 (it was 21:5,
 * which overlapped emc_rc and emc_pin_program_wait).
 *
 * (C) Copyright 2010 - 2012
 * NVIDIA Corporation <www.nvidia.com>
 */

#include <log.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <asm/arch/clock.h>
#include <asm/arch/sdram_param.h>
#include <asm/arch/tegra.h>
#include <asm/arch-tegra/ap.h>
#include <asm/arch-tegra/apb_misc.h>
#include <asm/arch-tegra/clk_rst.h>
#include <asm/arch-tegra/crypto.h>
#include <asm/arch-tegra/fuse.h>
#include <asm/arch-tegra/pmc.h>
#include <asm/arch-tegra/warmboot.h>
#include "../bct.h"

DECLARE_GLOBAL_DATA_PTR;

#define SIMPLE_PLLX		(CLOCK_ID_XCPU - CLOCK_ID_FIRST_SIMPLE)

#define PLLM_MISC_DCCON			BIT(20)
#define PLLM_WB0_OVERRIDE_FREQ_DCCON	BIT(30)

/* Set by warmboot_save_sdram_params(), checked by warmboot_prepare_code() */
static bool sdram_params_saved;

enum field_type {
	TYPE_SDRAM,
	TYPE_PLLX,
	TYPE_CONST,
};

struct pmc_scratch_field {
	enum field_type field_type;
	u32 offset_val;
	u32 mask;
	u32 shift_src;
	u32 shift_dst;
};

#define pllx_offset(member) offsetof(struct clk_pll_simple, member)
#define sdram_offset(member) offsetof(struct sdram_params, member)

#define field(type, param, field, dst)					\
	{								\
		.field_type = type,					\
		.offset_val = param,					\
		.mask = 0xfffffffful >> (31 - ((1 ? field) - (0 ? field))), \
		.shift_src = 0 ? field,					\
		.shift_dst = 0 ? dst,					\
	}

static const struct pmc_scratch_field scratch_3[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_PLLX, pllx_offset(pll_base), 4 : 0, 4 : 0),
	field(TYPE_PLLX, pllx_offset(pll_base), 17 : 8, 14 : 5),
	field(TYPE_PLLX, pllx_offset(pll_base), 22 : 20, 17 : 15),
	field(TYPE_PLLX, pllx_offset(pll_misc), 7 : 4, 21 : 18),
	field(TYPE_PLLX, pllx_offset(pll_base), 11 : 8, 25 : 22),
	field(TYPE_CONST, 0, 0 : 0, 26 : 26),
};

/*
 * Bit 31 is set as in NVIDIA's firmware (the Surface RT UEFI's NvLpxDxe and
 * L4T R16); our warm boot code always resumes the G cluster anyway.
 */
static const struct pmc_scratch_field scratch_4[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_CONST, -1, 9 : 0, 19 : 10),
	field(TYPE_CONST, 1, 0 : 0, 31 : 31),
};

static const struct pmc_scratch_field scratch_5_ddr3[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr3), 13 : 0, 13 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr2), 13 : 0, 27 : 14),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr3), 21 : 20, 29 : 28),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr2), 21 : 20, 31 : 30),
};

static const struct pmc_scratch_field scratch_5_lpddr2[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_mrw_lpddr2_zcal_wb), 23 : 16, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_mrw_lpddr2_zcal_wb), 7 : 0, 15 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw1), 23 : 16, 23 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw1), 7 : 0, 31 : 24),
};

static const struct pmc_scratch_field scratch_6_ddr3[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs_extra), 13 : 0, 13 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs), 13 : 0, 27 : 14),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs_extra), 21 : 20, 29 : 28),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs), 21 : 20, 31 : 30),
};

static const struct pmc_scratch_field scratch_6_lpddr2[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw3), 23 : 16, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw3), 7 : 0, 15 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw2), 23 : 16, 23 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw2), 7 : 0, 31 : 24),
};

static const struct pmc_scratch_field scratch_7_ddr3[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emrs), 13 : 0, 13 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emrs), 21 : 20, 15 : 14),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr3), 26 : 26, 16 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr2), 26 : 26, 17 : 17),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs_extra), 26 : 26, 18 : 18),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs), 26 : 26, 19 : 19),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emrs), 26 : 26, 20 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_zq_cal_ddr3_wb), 0 : 0, 21 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_zq_cal_ddr3_wb), 4 : 4, 22 : 22),
	field(TYPE_SDRAM, sdram_offset(emc_rfc), 8 : 0, 31 : 23),
};

/*
 * The boot ROM reads bits 31:16 of SCRATCH7 for all memory types (emc_rfc
 * included), and bits 15:0 as the LPDDR2 extra mode register only.
 */
static const struct pmc_scratch_field scratch_7_lpddr2[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw_extra), 23 : 16, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrw_extra), 7 : 0, 15 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr3), 26 : 26, 16 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emr2), 26 : 26, 17 : 17),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs_extra), 26 : 26, 18 : 18),
	field(TYPE_SDRAM, sdram_offset(emc_wb_mrs), 26 : 26, 19 : 19),
	field(TYPE_SDRAM, sdram_offset(emc_wb_emrs), 26 : 26, 20 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_zq_cal_ddr3_wb), 0 : 0, 21 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_zq_cal_ddr3_wb), 4 : 4, 22 : 22),
	field(TYPE_SDRAM, sdram_offset(emc_rfc), 8 : 0, 31 : 23),
};

static const struct pmc_scratch_field scratch_8[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 0 : 0, 0 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 2 : 2, 1 : 1),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 4 : 4, 2 : 2),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 5 : 5, 3 : 3),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 7 : 6, 5 : 4),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 11 : 8, 9 : 6),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 25 : 16, 19 : 10),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 27 : 27, 20 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll), 29 : 28, 22 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl), 5 : 5, 23 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl), 10 : 10, 24 : 24),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl), 22 : 16, 31 : 25),
};

static const struct pmc_scratch_field scratch_9[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[0]), 4 : 0, 4 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[0]), 22 : 8, 19 : 5),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 0 : 0, 20 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 2 : 2, 21 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 18 : 14, 26 : 22),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 23 : 19, 31 : 27),
};

static const struct pmc_scratch_field scratch_10[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[0]), 4 : 0, 4 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[0]), 22 : 8, 19 : 5),
	field(TYPE_SDRAM, sdram_offset(emc_auto_cal_config), 4 : 0, 24 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_auto_cal_config), 12 : 8, 29 : 25),
	field(TYPE_SDRAM, sdram_offset(emc_auto_cal_config), 30 : 30, 30 : 30),
	field(TYPE_SDRAM, sdram_offset(emc_cfg), 21 : 21, 31 : 31),
};

static const struct pmc_scratch_field scratch_11[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dq[0]), 4 : 0, 4 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dq[0]), 22 : 8, 19 : 5),
	field(TYPE_SDRAM, sdram_offset(emc_sel_dpd_ctrl), 5 : 0, 25 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_sel_dpd_ctrl), 9 : 8, 27 : 26),
	field(TYPE_SDRAM, sdram_offset(emc_sel_dpd_ctrl), 18 : 16, 30 : 28),
	field(TYPE_SDRAM, sdram_offset(emc_adr_cfg), 7 : 7, 31 : 31)
};

static const struct pmc_scratch_field scratch_12[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_cfg2), 14 : 7, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_cfg2), 19 : 18, 9 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_cfg2), 22 : 22, 10 : 10),
	field(TYPE_SDRAM, sdram_offset(emc_cfg2), 30 : 24, 17 : 11),
	field(TYPE_SDRAM, sdram_offset(emc_trefbw), 13 : 0, 31 : 18),
};

static const struct pmc_scratch_field scratch_13[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_zcal_mrw_cmd), 7 : 0, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_zcal_mrw_cmd), 23 : 16, 15 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[1]), 22 : 8, 30 : 16),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg), 0 : 0, 31 : 31),
};

static const struct pmc_scratch_field scratch_14[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[2]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[3]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_dev_select), 1 : 0, 31 : 30),
};

static const struct pmc_scratch_field scratch_15[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[4]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[5]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_dig_dll_period_wb), 1 : 0, 31 : 30),
};

static const struct pmc_scratch_field scratch_16[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[6]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dqs[7]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_misc0), 27 : 27, 30 : 30),
	field(TYPE_SDRAM, sdram_offset(emc_wb_ext_mode_reg_enable), 0 : 0, 31 : 31),
};

static const struct pmc_scratch_field scratch_17[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[1]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[2]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(mc_clken_override_all_wb), 0 : 0, 30 : 30),
	field(TYPE_SDRAM, sdram_offset(emc_clken_override_all_wb), 0 : 0, 31 : 31),
};

static const struct pmc_scratch_field scratch_18[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[3]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[4]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_mrs_wb_enable), 0 : 0, 30 : 30),
	field(TYPE_SDRAM, sdram_offset(emc_zcal_wb_enable), 0 : 0, 31 : 31),
};

static const struct pmc_scratch_field scratch_19[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[5]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[6]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 1 : 0, 31 : 30),
};

static const struct pmc_scratch_field scratch_22[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_quse[7]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dq[1]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 3 : 2, 31 : 30),
};

static const struct pmc_scratch_field scratch_23[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dq[2]), 22 : 8, 14 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dll_xform_dq[3]), 22 : 8, 29 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_clock_source), 1 : 0, 31 : 30),
};

static const struct pmc_scratch_field scratch_24[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_zcal_interval), 23 : 10, 13 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 0 : 0, 14 : 14),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 2 : 2, 15 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 3 : 3, 16 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 4 : 4, 17 : 17),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 5 : 5, 18 : 18),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 9 : 9, 19 : 19),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 10 : 10, 20 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 11 : 11, 21 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 12 : 12, 22 : 22),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 13 : 13, 23 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl2), 27 : 24, 27 : 24),
	field(TYPE_SDRAM, sdram_offset(emc_rrd), 3 : 0, 31 : 28),
};

static const struct pmc_scratch_field scratch_25[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl), 0 : 0, 0 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl), 10 : 8, 3 : 1),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl), 14 : 12, 6 : 4),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl), 18 : 16, 9 : 7),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl), 26 : 24, 12 : 10),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_override), 27 : 27, 13 : 13),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_override), 26 : 26, 14 : 14),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_override), 24 : 24, 15 : 15),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_override), 16 : 16, 16 : 16),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_override), 10 : 10, 17 : 17),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_override), 7 : 0, 25 : 18),
	field(TYPE_SDRAM, sdram_offset(emc_ras), 5 : 0, 31 : 26),
};

static const struct pmc_scratch_field scratch_26[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_refresh), 15 : 6, 9 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_zcal_wait_cnt), 9 : 0, 19 : 10),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl2), 2 : 0, 22 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl2), 27 : 26, 24 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl2), 29 : 28, 26 : 25),
	field(TYPE_SDRAM, sdram_offset(emc_xm2vttgen_pad_ctrl2), 31 : 30, 28 : 27),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg6), 2 : 0, 31 : 29),
};

static const struct pmc_scratch_field scratch_27[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2quse_pad_ctrl), 0 : 0, 0 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2quse_pad_ctrl), 2 : 2, 1 : 1),
	field(TYPE_SDRAM, sdram_offset(emc_xm2quse_pad_ctrl), 3 : 3, 2 : 2),
	field(TYPE_SDRAM, sdram_offset(emc_xm2quse_pad_ctrl), 4 : 4, 3 : 3),
	field(TYPE_SDRAM, sdram_offset(emc_xm2quse_pad_ctrl), 5 : 5, 4 : 4),
	field(TYPE_SDRAM, sdram_offset(emc_xm2quse_pad_ctrl), 27 : 24, 8 : 5),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg_dev0), 2 : 0, 11 : 9),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg_dev0), 9 : 8, 13 : 12),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg_dev0), 19 : 16, 17 : 14),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg_dev1), 2 : 0, 20 : 18),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg_dev1), 9 : 8, 22 : 21),
	field(TYPE_SDRAM, sdram_offset(mc_emem_adr_cfg_dev1), 19 : 16, 26 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_r2w), 4 : 0, 31 : 27),
};

static const struct pmc_scratch_field scratch_28[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_spare), 31 : 24, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_rsv), 7 : 0, 15 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_xm2comp_pad_ctrl), 3 : 0, 19 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_xm2comp_pad_ctrl), 7 : 5, 22 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_xm2comp_pad_ctrl), 10 : 10, 23 : 23),
	field(TYPE_SDRAM, sdram_offset(mc_emem_arb_rsv), 7 : 0, 31 : 24),
};

static const struct pmc_scratch_field scratch_29[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_timing_control_wait), 7 : 0, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_zcal_wb_wait), 7 : 0, 15 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_auto_cal_wait), 7 : 0, 23 : 16),
	field(TYPE_SDRAM, sdram_offset(wb_wait), 7 : 0, 31 : 24),
};

static const struct pmc_scratch_field scratch_30[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_pin_program_wait), 7 : 0, 7 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_rc), 6 : 0, 14 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[0]), 6 : 0, 21 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[1]), 6 : 0, 28 : 22),
	field(TYPE_SDRAM, sdram_offset(emc_extra_refresh_num), 2 : 0, 31 : 29),
};

static const struct pmc_scratch_field scratch_31[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[2]), 6 : 0, 6 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[3]), 6 : 0, 13 : 7),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[4]), 6 : 0, 20 : 14),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[5]), 6 : 0, 27 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_rext), 3 : 0, 31 : 28),
};

static const struct pmc_scratch_field scratch_32[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[6]), 6 : 0, 6 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_dli_trim_txdqs[7]), 6 : 0, 13 : 7),
	field(TYPE_SDRAM, sdram_offset(emc_rp), 5 : 0, 19 : 14),
	field(TYPE_SDRAM, sdram_offset(emc_w2p), 5 : 0, 25 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_rd_rcd), 5 : 0, 31 : 26),
};

static const struct pmc_scratch_field scratch_33[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wr_rcd), 5 : 0, 5 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_tfaw), 5 : 0, 11 : 6),
	field(TYPE_SDRAM, sdram_offset(emc_trpab), 5 : 0, 17 : 12),
	field(TYPE_SDRAM, sdram_offset(emc_odt_write), 2 : 0, 20 : 18),
	field(TYPE_SDRAM, sdram_offset(emc_odt_write), 4 : 4, 21 : 21),
	field(TYPE_SDRAM, sdram_offset(emc_odt_write), 30 : 30, 22 : 22),
	field(TYPE_SDRAM, sdram_offset(emc_odt_write), 31 : 31, 23 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl3), 0 : 0, 24 : 24),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl3), 5 : 5, 25 : 25),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl3), 27 : 24, 29 : 26),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 7 : 7, 31 : 31),
	field(TYPE_SDRAM, sdram_offset(ahb_arbitration_xbar_ctrl_mem_init_done), 0 : 0, 30 : 30),
};

static const struct pmc_scratch_field scratch_40[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_w2r), 4 : 0, 4 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_r2p), 4 : 0, 9 : 5),
	field(TYPE_SDRAM, sdram_offset(emc_quse), 4 : 0, 14 : 10),
	field(TYPE_SDRAM, sdram_offset(emc_qrst), 4 : 0, 19 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_rdv), 4 : 0, 24 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_ctt), 4 : 0, 29 : 25),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 8 : 8, 30 : 30),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 9 : 9, 31 : 31),
};

static const struct pmc_scratch_field scratch_42[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_wdv), 3 : 0, 3 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_qsafe), 3 : 0, 7 : 4),
	field(TYPE_SDRAM, sdram_offset(emc_wext), 3 : 0, 11 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 15 : 13, 25 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_cfg5), 12 : 12, 26 : 26),
	field(TYPE_SDRAM, sdram_offset(emc_quse_extra), 3 : 0, 31 : 28),
	field(TYPE_SDRAM, sdram_offset(memory_type), 2 : 0, 14 : 12),
	field(TYPE_SDRAM, sdram_offset(emc_clock_divider), 7 : 0, 22 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_clock_use_pllmud), 0 : 0, 27 : 27),
};

static const struct pmc_scratch_field scratch_44[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl), 6 : 6, 0 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl), 8 : 8, 1 : 1),
	field(TYPE_SDRAM, sdram_offset(emc_ar2pden), 8 : 0, 10 : 2),
	field(TYPE_SDRAM, sdram_offset(emc_fbio_spare), 23 : 16, 18 : 11),
	field(TYPE_SDRAM, sdram_offset(emc_cfg_rsv), 15 : 8, 26 : 19),
	field(TYPE_SDRAM, sdram_offset(emc_ctt_term_ctrl), 12 : 8, 31 : 27),
};

static const struct pmc_scratch_field scratch_45[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_pchg2pden), 5 : 0, 5 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_act2pden), 5 : 0, 11 : 6),
	field(TYPE_SDRAM, sdram_offset(emc_rw2pden), 5 : 0, 17 : 12),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl2), 18 : 14, 22 : 18),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl2), 23 : 19, 27 : 23),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl2), 27 : 24, 31 : 28),
};

static const struct pmc_scratch_field scratch_46[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl), 4 : 0, 4 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl), 12 : 8, 9 : 5),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl), 18 : 14, 14 : 10),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl), 23 : 19, 19 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl), 18 : 14, 24 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl), 23 : 19, 29 : 25),
	field(TYPE_SDRAM, sdram_offset(emc_cfg2), 17 : 16, 31 : 30),
};

static const struct pmc_scratch_field scratch_47[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2cmd_pad_ctrl2), 31 : 28, 3 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl), 27 : 24, 7 : 4),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dqs_pad_ctrl), 31 : 28, 11 : 8),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl), 27 : 24, 15 : 12),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl), 31 : 28, 19 : 16),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 27 : 24, 23 : 20),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 31 : 28, 27 : 24),
	field(TYPE_SDRAM, sdram_offset(emc_ctt_term_ctrl), 2 : 0, 30 : 28),
	field(TYPE_SDRAM, sdram_offset(emc_cfg), 22 : 22, 31 : 31),
};

static const struct pmc_scratch_field scratch_48[] = {
	field(TYPE_CONST, 0, 31 : 0, 31 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl2), 18 : 16, 2 : 0),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl2), 22 : 20, 5 : 3),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl2), 26 : 24, 8 : 6),
	field(TYPE_SDRAM, sdram_offset(emc_xm2dq_pad_ctrl2), 30 : 28, 11 : 9),
	field(TYPE_SDRAM, sdram_offset(emc_xm2clk_pad_ctrl), 13 : 11, 14 : 12),
	field(TYPE_SDRAM, sdram_offset(emc_cfg2), 21 : 20, 16 : 15),
	field(TYPE_SDRAM, sdram_offset(emc_cfg), 23 : 23, 17 : 17),
};

struct pmc_scratch_reg {
	const struct pmc_scratch_field *fields;
	u32 scratch_off;
	u32 num_fields;
};

#define scratch(num, field_list)					\
	{								\
		.scratch_off = offsetof(struct pmc_ctlr, num),		\
		.fields = field_list,					\
		.num_fields = ARRAY_SIZE(field_list),			\
	}

static const struct pmc_scratch_reg scratch[] = {
	scratch(pmc_scratch3, scratch_3),
	scratch(pmc_scratch4, scratch_4),
	scratch(pmc_scratch5, scratch_5_ddr3),
	scratch(pmc_scratch6, scratch_6_ddr3),
	scratch(pmc_scratch7, scratch_7_ddr3),
	scratch(pmc_scratch8, scratch_8),
	scratch(pmc_scratch9, scratch_9),
	scratch(pmc_scratch10, scratch_10),
	scratch(pmc_scratch11, scratch_11),
	scratch(pmc_scratch12, scratch_12),
	scratch(pmc_scratch13, scratch_13),
	scratch(pmc_scratch14, scratch_14),
	scratch(pmc_scratch15, scratch_15),
	scratch(pmc_scratch16, scratch_16),
	scratch(pmc_scratch17, scratch_17),
	scratch(pmc_scratch18, scratch_18),
	scratch(pmc_scratch19, scratch_19),
	scratch(pmc_scratch22, scratch_22),
	scratch(pmc_scratch23, scratch_23),
	scratch(pmc_scratch24, scratch_24),
	scratch(pmc_scratch25, scratch_25),
	scratch(pmc_scratch26, scratch_26),
	scratch(pmc_scratch27, scratch_27),
	scratch(pmc_scratch28, scratch_28),
	scratch(pmc_scratch29, scratch_29),
	scratch(pmc_scratch30, scratch_30),
	scratch(pmc_scratch31, scratch_31),
	scratch(pmc_scratch32, scratch_32),
	scratch(pmc_scratch33, scratch_33),
	scratch(pmc_scratch40, scratch_40),
	scratch(pmc_scratch42, scratch_42),
	scratch(pmc_scratch44, scratch_44),
	scratch(pmc_scratch45, scratch_45),
	scratch(pmc_scratch46, scratch_46),
	scratch(pmc_scratch47, scratch_47),
	scratch(pmc_scratch48, scratch_48),
};

static const struct pmc_scratch_reg scratch_lpddr2[] = {
	scratch(pmc_scratch5, scratch_5_lpddr2),
	scratch(pmc_scratch6, scratch_6_lpddr2),
	scratch(pmc_scratch7, scratch_7_lpddr2),
};

static void set_scratch(const struct pmc_scratch_reg *scratch, const struct sdram_params *sdram)
{
	struct clk_rst_ctlr *clkrst = (struct clk_rst_ctlr *)NV_PA_CLK_RST_BASE;
	u32 reg = 0, i;

	for (i = 0; i < scratch->num_fields; i++) {
		const struct pmc_scratch_field *field = &scratch->fields[i];
		u32 val;

		switch (field->field_type) {
		case TYPE_SDRAM:
			val = *(const u32 *)((const char *)sdram + field->offset_val);
			break;

		case TYPE_PLLX:
			val = readl((char *)&clkrst->crc_pll_simple[SIMPLE_PLLX] +
				    field->offset_val);
			break;

		case TYPE_CONST:
			val = field->offset_val;
			break;

		default:
			continue;
		}

		val >>= field->shift_src;
		val &= field->mask;
		val <<= field->shift_dst;
		reg |= val;
	}

	writel(reg, NV_PA_PMC_BASE + scratch->scratch_off);
}

int warmboot_save_sdram_params(void)
{
	struct apb_misc_pp_ctlr *apb_misc = (struct apb_misc_pp_ctlr *)NV_PA_APB_MISC_BASE;
	struct clk_rst_ctlr *clkrst = (struct clk_rst_ctlr *)NV_PA_CLK_RST_BASE;
	struct pmc_ctlr *pmc = (struct pmc_ctlr *)NV_PA_PMC_BASE;
	const struct nvboot_config_table *bct;
	const struct sdram_params *sdram;
	u32 ram_code, i;

	BUILD_BUG_ON(sizeof(bct->sdram) != NVBOOT_MAX_SDRAM_SETS * sizeof(struct sdram_params));

	bct = (const struct nvboot_config_table *)readl(NV_PA_BASE_SRAM + NVBOOTINFOTABLE_BCTPTR);

	/*
	 * The boot ROM picks one of the (up to four) BCT SDRAM sets with the
	 * low two bits of the RAM code straps.
	 */
	ram_code = (readl(&apb_misc->strapping_opt_a) &
		    STRAP_OPT_A_RAM_CODE_MASK) >> STRAP_OPT_A_RAM_CODE_SHIFT;
	ram_code &= NVBOOT_MAX_SDRAM_SETS - 1;

	if (ram_code >= bct->num_sdram_sets) {
		log_err("LP0: no BCT SDRAM set for RAM code %u (%u sets)\n",
			ram_code, bct->num_sdram_sets);
		return -EINVAL;
	}
	sdram = (const struct sdram_params *)bct->sdram + ram_code;

	if (sdram->memory_type != MEMORY_TYPE_DDR3 && sdram->memory_type != MEMORY_TYPE_LPDDR2) {
		log_err("LP0: unexpected memory type %u in the BCT\n", sdram->memory_type);
		return -EINVAL;
	}

	for (i = 0; i < ARRAY_SIZE(scratch); i++)
		set_scratch(&scratch[i], sdram);

	if (sdram->memory_type == MEMORY_TYPE_LPDDR2)
		for (i = 0; i < ARRAY_SIZE(scratch_lpddr2); i++)
			set_scratch(&scratch_lpddr2[i], sdram);

	/*
	 * On LP0 exit the PMC restarts PLLM (the memory clock) from
	 * PLLM_WB0_OVERRIDE_FREQ. After a normal boot the vendor first stage
	 * leaves DCCON (bit 30) set there, but after an RCM/APX boot the boot
	 * ROM leaves it clear: PLLM then restarts without duty cycle
	 * correction and DRAM data gets corrupted. Copy DCCON from the
	 * running PLLM (PLLM_MISC bit 20). The override itself is not enabled
	 * here (the kernel enables it at LP0 entry), so this write is inert.
	 */
	if (readl(&clkrst->crc_pll[CLOCK_ID_MEMORY].pll_misc) & PLLM_MISC_DCCON)
		setbits_le32(&pmc->pmc_pllm_wb0_ovrride_frq,
			     PLLM_WB0_OVERRIDE_FREQ_DCCON);

	/*
	 * SCRATCH2 holds the PLLM boot configuration for LP0: NVIDIA's
	 * kernel saves PLLM_WB0_OVERRIDE_FREQ there at clock init, for its
	 * LP0 entry code to restore (tegra3_clocks.c). NVIDIA's firmware
	 * writes all ones here, and mainline Linux leaves it alone, so do it
	 * here, after the DCCON fixup.
	 */
	writel(readl(&pmc->pmc_pllm_wb0_ovrride_frq), &pmc->pmc_scratch2);
	log_debug("LP0: PLLM_WB0_OVERRIDE_FREQ %08x\n", readl(&pmc->pmc_pllm_wb0_ovrride_frq));
	sdram_params_saved = true;

	return 0;
}

static void determine_crypto_options(int *is_encrypted, int *is_signed)
{
	switch (tegra_fuse_get_operation_mode()) {
	case MODE_ODM_PRODUCTION_SECURE:
		*is_encrypted = 1;
		*is_signed = 1;
		break;

	case MODE_ODM_PRODUCTION_OPEN:
	case MODE_PRODUCTION:
		*is_encrypted = 0;
		*is_signed = 1;
		break;

	case MODE_UNDEFINED:
	default:
		*is_encrypted = 0;
		*is_signed = 0;
		break;
	}
}

static int encrypt_wb_code(u8 *source, u8 *destination, u32 length)
{
	source += offsetof(struct wb_header, random_aes_block);
	destination += offsetof(struct wb_header, random_aes_block);
	length -= offsetof(struct wb_header, random_aes_block);

	return encrypt_data_block(source, destination, length);
}

static int sign_wb_code(u32 start, u32 length)
{
	int err;
	u8 *source;
	u8 *hash;

	/* Calculate AES block parameters. */
	source = (u8 *)(start + offsetof(struct wb_header, random_aes_block));
	length -= offsetof(struct wb_header, random_aes_block);
	hash = (u8 *)(start + offsetof(struct wb_header, hash));
	err = sign_data_block(source, length, hash);

	return err;
}

int warmboot_prepare_code(u32 seg_address, u32 seg_length)
{
	int err = 0;
	u32 length;
	struct wb_header *dst_header;
	int is_encrypted;
	int is_signed;

	/* The boot ROM cannot restore SDRAM without the saved parameters */
	if (!sdram_params_saved) {
		log_warning("LP0: disabled, SDRAM parameters not saved\n");
		return -EINVAL;
	}

	/* Determine crypto options. */
	determine_crypto_options(&is_encrypted, &is_signed);

	/* Get the actual code limits. */
	length = roundup(((u32)wb_end - (u32)wb_start), 16);

	/*
	 * The region specified by seg_address must be in SDRAM and must be
	 * nonzero in length.
	 */
	if (seg_length == 0 || seg_address < NV_PA_SDRAM_BASE ||
	    seg_address + seg_length >= NV_PA_SDRAM_BASE + gd->ram_size) {
		err = -EFAULT;
		goto fail;
	}

	/* Things must be 16-byte aligned. */
	if ((seg_length & 0xF) || (seg_address & 0xF)) {
		err = -EINVAL;
		goto fail;
	}

	/* Check if the code fits (destination includes wb_header + wb code) */
	if (seg_length < (length + sizeof(struct wb_header))) {
		err = -EINVAL;
		goto fail;
	}

	/* The header, random_aes_block included, starts out zeroed */
	dst_header = (struct wb_header *)seg_address;
	memset(dst_header, 0, sizeof(*dst_header));

	/* Populate the header. */
	dst_header->length_insecure = length + sizeof(struct wb_header);
	dst_header->length_secure = length + sizeof(struct wb_header);
	dst_header->destination = NV_WB_RUN_ADDRESS;
	dst_header->entry_point = NV_WB_RUN_ADDRESS;
	dst_header->code_length = length;

	/* copy the wb code directly following dst_header */
	memcpy((char *)(dst_header + 1), (char *)wb_start, length);

	if (is_encrypted) {
		/*
		 * Encrypt in place everything from random_aes_block on: the
		 * header fields that the boot ROM reads (length_secure,
		 * destination, entry_point, code_length) and the code. This
		 * fails if an earlier bootloader cleared the SBK key slot.
		 */
		err = encrypt_wb_code((u8 *)dst_header, (u8 *)dst_header,
				      length + sizeof(struct wb_header));
		if (err)
			goto fail;
	}

	if (is_signed)
		err = sign_wb_code(seg_address, dst_header->length_insecure);

fail:
	if (err) {
		log_warning("LP0: cannot prepare the warm boot code: %d\n", err);
		return err;
	}

	warmboot_code_addr = seg_address;
	warmboot_code_size = seg_length;
	log_info("LP0: warm boot code at 0x%08x, %s\n", seg_address,
		 is_encrypted ? "encrypted and signed" :
		 is_signed ? "signed" : "plain");

	return 0;
}
