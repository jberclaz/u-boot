# SPDX-License-Identifier: GPL-2.0
#
# Copyright (c) 2010-2012, NVIDIA CORPORATION.  All rights reserved.

obj-$(CONFIG_XPL_BUILD) += cpu.o

obj-y	+= clock.o

# The AVP is ARMv4T architecture so we must use special compiler
# flags for any startup files it might use.
CFLAGS_warmboot_avp.o = -march=armv4t -U__LINUX_ARM_ARCH__ \
	-D__LINUX_ARM_ARCH__=4
# The code runs on its own from IRAM: no lookup tables in .rodata
CFLAGS_warmboot_avp.o += -fno-tree-switch-conversion -fno-jump-tables
CFLAGS_REMOVE_warmboot_avp.o := $(LTO_CFLAGS)

obj-$(CONFIG_TEGRA_LP0) += warmboot.o warmboot_avp.o
