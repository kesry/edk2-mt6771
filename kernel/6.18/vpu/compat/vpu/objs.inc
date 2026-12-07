# Extra objects of the vendor VPU stack: the compat shims that carry the
# platform services mainline does not have (ION, M4U, MTK IOMMU callbacks).
# Included into the generated Kbuild after "a3-vpu-y := ...", so plain
# appending is enough.  Paths are relative to the module build directory.
a3-vpu-y += compat/vpu/shims/vpu_plat_compat.o
