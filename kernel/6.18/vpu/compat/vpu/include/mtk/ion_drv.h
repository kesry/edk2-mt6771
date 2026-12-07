/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <mtk/ion_drv.h>
 *
 * Vendor equivalent: drivers/staging/android/ion/mtk/ion_drv.h.
 * Only the command enums and the two parameter structs the VPU driver
 * actually uses are reproduced; the layout matches the vendor header so that
 * the vendor call sites compile untouched.  ion_kernel_ioctl() is a partially
 * functional stub (see the README: "functional gaps").
 */
#ifndef __ION_DRV_H__
#define __ION_DRV_H__

#include <linux/types.h>
#include <ion.h>

#define BACKTRACE_SIZE 10
#define ION_MM_DBG_NAME_LEN 48
#define ION_MM_SF_BUF_INFO_LEN 16

enum ION_CMDS {
	ION_CMD_SYSTEM,
	ION_CMD_MULTIMEDIA,
	ION_CMD_MULTIMEDIA_SEC
};

enum ION_MM_CMDS {
	ION_MM_CONFIG_BUFFER,
	ION_MM_SET_DEBUG_INFO,
	ION_MM_GET_DEBUG_INFO,
	ION_MM_SET_SF_BUF_INFO,
	ION_MM_GET_SF_BUF_INFO,
	ION_MM_CONFIG_BUFFER_EXT,
	ION_MM_ACQ_CACHE_POOL,
	ION_MM_QRY_CACHE_POOL,
	ION_MM_GET_IOVA,
	ION_MM_GET_IOVA_EXT,
};

enum ION_SYS_CMDS {
	ION_SYS_CACHE_SYNC,
	ION_SYS_GET_PHYS,
	ION_SYS_GET_CLIENT,
	ION_SYS_SET_HANDLE_BACKTRACE,
	ION_SYS_SET_CLIENT_NAME,
	ION_SYS_DMA_OP,
};

/* vendor: ION_FLAG_GET_FIXED_PHYS 0x103, kept as-is for the call sites */
#define ION_FLAG_GET_FIXED_PHYS 0x103

struct ion_sys_get_phys_param {
	union {
		int handle;
		struct ion_handle *kernel_handle;
	};
	unsigned long phy_addr;
	unsigned long len;
};

struct ion_sys_data {
	enum ION_SYS_CMDS sys_cmd;
	union {
		struct ion_sys_get_phys_param get_phys_param;
	};
};

struct ion_mm_config_buffer_param {
	union {
		int handle;
		struct ion_handle *kernel_handle;
	};
	int module_id;
	unsigned int security;
	unsigned int coherent;
	unsigned int reserve_iova_start;
	unsigned int reserve_iova_end;
};

struct ion_mm_data {
	enum ION_MM_CMDS mm_cmd;
	union {
		struct ion_mm_config_buffer_param config_buffer_param;
	};
};

#endif /* __ION_DRV_H__ */
