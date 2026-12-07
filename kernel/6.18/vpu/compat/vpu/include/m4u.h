/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <m4u.h> + M4U port ids
 *
 * Vendor equivalent: drivers/misc/mediatek/m4u/mt6771/m4u.h ->
 * ../2.4/m4u_v2.h + m4u_port.h.
 *
 * M4U (MediaTek's IOMMU wrapper) does not exist in mainline.  Reimplemented on
 * the generic IOMMU API in compat/vpu/shims/vpu_plat_compat.c:
 *   m4u_create_client()  -> resolve the VPU platform device + its iommu_domain
 *   m4u_alloc_mva()      -> iommu_map(domain, iova, pa, size, prot)
 *   m4u_dealloc_mva()    -> iommu_unmap()
 * The IOVA comes from a bump allocator over the vendor's own VPU IOVA window
 * (0x7DA0_0000..0x8260_0000), NOT from the mainline dma-iommu allocator --
 * see README.md, "functional gaps".
 */
#ifndef __M4U_H__
#define __M4U_H__

#include <linux/types.h>
#include <linux/scatterlist.h>

struct m4u_client_t;

/*
 * Port ids: mainline has no m4u_port.h, so only the VPU ports are defined.
 * The numbers are the mt6771 values (m4u/mt6771/m4u_port.h: VPU0=92, VPU1=93);
 * they are only used as an index/label by the shim and the fault callback.
 */
enum {
	M4U_PORT_VPU0 = 92,
	M4U_PORT_VPU1,
	M4U_PORT_NR
};

/* protection flags -- values from m4u/2.4/m4u_v2_ext.h */
#define M4U_PROT_READ	(1 << 0)
#define M4U_PROT_WRITE	(1 << 1)
#define M4U_PROT_CACHE	(1 << 2)
#define M4U_PROT_SHARE	(1 << 3)
#define M4U_PROT_SEC	(1 << 4)

/* allocation flags -- values from m4u/2.4/m4u_v2_ext.h */
#define M4U_FLAGS_SEQ_ACCESS	(1 << 0)
#define M4U_FLAGS_FIX_MVA	(1 << 1)
#define M4U_FLAGS_SEC_SHAREABLE	(1 << 2)
#define M4U_FLAGS_START_FROM	(1 << 3)
#define M4U_FLAGS_SG_READY	(1 << 4)

enum m4u_callback_ret_t {
	M4U_CALLBACK_HANDLED,
	M4U_CALLBACK_NOT_HANDLED,
};

typedef enum m4u_callback_ret_t (m4u_fault_callback_t)(int port,
		unsigned int mva, void *data);

struct M4U_PORT_STRUCT {
	int ePortID;
	unsigned int Virtuality;
	unsigned int Security;
	unsigned int domain;
	unsigned int Distance;
	unsigned int Direction;
};

enum M4U_CACHE_SYNC_ENUM {
	M4U_CACHE_CLEAN_BY_RANGE,
	M4U_CACHE_INVALID_BY_RANGE,
	M4U_CACHE_FLUSH_BY_RANGE,
	M4U_CACHE_CLEAN_ALL,
	M4U_CACHE_INVALID_ALL,
	M4U_CACHE_FLUSH_ALL,
};

struct m4u_client_t *m4u_create_client(void);
int m4u_destroy_client(struct m4u_client_t *client);

int m4u_alloc_mva(struct m4u_client_t *client, int port,
		  unsigned long va, struct sg_table *sg_table,
		  unsigned int size, unsigned int prot, unsigned int flags,
		  unsigned int *pMva);
int m4u_dealloc_mva(struct m4u_client_t *client, int port, unsigned int mva);
int m4u_config_port(struct M4U_PORT_STRUCT *pM4uPort);
int m4u_cache_sync(struct m4u_client_t *client, int port,
		   unsigned long va, unsigned int size, unsigned int mva,
		   enum M4U_CACHE_SYNC_ENUM sync_type);

int m4u_register_fault_callback(int port, m4u_fault_callback_t *fn,
				void *data);
int m4u_unregister_fault_callback(int port);

#endif /* __M4U_H__ */
