# SPDX-License-Identifier: GPL-2.0
# Out-of-tree build wrapper, used by the LineageOS inline kernel build
# (TARGET_KERNEL_EXT_MODULES) and by any "make -C <kernel> M=<this dir>" build.
KERNEL_SRC ?= /lib/modules/$(shell uname -r)/build
M ?= $(shell pwd)
MODULE_DIR := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
KBUILD_OPTIONS += KBUILD_EXTRA_SYMBOLS="$(MODULE_DIR)/../lct_tp/Module.symvers $(MODULE_DIR)/../xiaomi_touch/Module.symvers $(MODULE_DIR)/qpnp-smb5-stock.symvers"

all: modules

modules modules_install clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(M) $@ $(KBUILD_OPTIONS)
