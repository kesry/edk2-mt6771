# Out-of-tree Kbuild for a3-pinctrl-msdc1.
#
# Built by Tools/build-kernel.sh:
#
#   make -C <kernel-src> M=kernel/6.18/pinctrl/a3-pinctrl-msdc1 modules
#
# against the same tree the Image comes from, so the vermagic matches and the
# module loads on the running kernel. It is not part of Image and it is not
# autoloaded (no MODULE_DEVICE_TABLE / no alias): running it is a decision made
# with insmod, see a3-pinctrl-msdc1.c.
obj-m += a3-pinctrl-msdc1.o
