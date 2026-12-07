/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <ion.h> (vendor: drivers/staging/android/ion/ion.h)
 *
 * Android ION is gone from mainline.  Everything the VPU driver needs is
 * rebuilt on dma-buf:
 *   ion_import_dma_buf_fd() -> dma_buf_get()
 *   ion_map_kernel()        -> dma_buf_vmap()
 *   ion_unmap_kernel()      -> dma_buf_vunmap()
 *   ion_free()              -> dma_buf_put()
 *   ion_alloc()             -> dma_alloc_coherent() on the VPU device, because
 *                              mainline's dma-heap has no in-kernel allocation
 *                              entry point exported to modules.
 * Implemented in compat/vpu/shims/ion_compat.c.
 */
#ifndef _VPU_COMPAT_ION_H
#define _VPU_COMPAT_ION_H

#include <linux/types.h>
#include <linux/err.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/device.h>
#include <linux/iosys-map.h>

struct ion_device;

#define ION_FLAG_CACHED		(1 << 0)
#define ION_FLAG_CACHED_NEEDS_SYNC (1 << 1)

/*
 * Both are opaque to the vendor code, which only ever holds pointers and
 * passes them back.  They are fully defined here so the shim .c is trivial.
 */
struct ion_client {
	char name[32];
};

struct ion_handle {
	struct dma_buf *dma_buf;	/* imported dma-buf, NULL for ion_alloc() */
	struct device *dev;		/* device of a coherent allocation */
	void *cpu;			/* kernel mapping / coherent VA */
	dma_addr_t dma;			/* bus address of a coherent allocation */
	size_t size;
	unsigned int heap_mask;
	bool is_vmapped;
	struct iosys_map map;		/* dma_buf_vmap() cookie */
};

/* The vendor code passes g_ion_device to ion_client_create(); unused here. */
#define g_ion_device ((struct ion_device *)NULL)

struct ion_client *ion_client_create(struct ion_device *dev, const char *name);
void ion_client_destroy(struct ion_client *client);

struct ion_handle *ion_alloc(struct ion_client *client, size_t len,
			     size_t align, unsigned int heap_mask,
			     unsigned int flags);
struct ion_handle *ion_import_dma_buf_fd(struct ion_client *client, int fd);
struct ion_handle *ion_import_dma_buf(struct ion_client *client,
				      struct dma_buf *dmabuf);

void ion_free(struct ion_client *client, struct ion_handle *handle);

void *ion_map_kernel(struct ion_client *client, struct ion_handle *handle);
void ion_unmap_kernel(struct ion_client *client, struct ion_handle *handle);

int ion_kernel_ioctl(struct ion_client *client, unsigned int cmd,
		     unsigned long arg);

#endif /* _VPU_COMPAT_ION_H */
