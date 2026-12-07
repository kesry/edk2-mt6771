// SPDX-License-Identifier: GPL-2.0
/*
 * VPU compat layer: platform services (ION, M4U, MTK-IOMMU fault callbacks).
 *
 * These are the vendor APIs for which mainline Linux 6.18 has an equivalent
 * but with a different shape:
 *
 *   ION (Android, removed)      -> dma-buf + dma_alloc_coherent
 *   M4U (MTK IOMMU wrapper)     -> iommu_map()/iommu_unmap() on the VPU device
 *   mtk_iommu fault callback    -> iommu_set_fault_handler()
 *
 * What is real and what is not is documented per function below and in
 * compat/vpu/README.md.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/iommu.h>
#include <linux/dma-buf.h>
#include <linux/iosys-map.h>
#include <linux/mutex.h>
#include <linux/err.h>

#include <ion.h>
#include <mtk/ion_drv.h>
#include <m4u.h>
#include <mach/mt_iommu.h>

/* dma-buf is exported in the DMA_BUF symbol namespace (EXPORT_SYMBOL_NS_GPL) */
MODULE_IMPORT_NS("DMA_BUF");

/* The VPU IOVA window the vendor driver reserves for itself. */
#define VPU_COMPAT_IOVA_START	0x7DA00000UL
#define VPU_COMPAT_IOVA_END	0x82600000UL

#define VPU_COMPAT_MAX_MAPS	32
#define VPU_COMPAT_MAX_CB	8

static void vpu_compat_log_once(const char *what)
{
	static bool warned;

	if (!warned) {
		warned = true;
		pr_warn("[vpu-compat] %s\n", what);
	}
}

/*
 * The vendor driver never hands its struct device to the shims, so the device
 * is looked up from the device tree by the compatible strings the vendor
 * driver binds to.  Cached after the first success.  Returns NULL when the DT
 * has no VPU node (then every IOMMU/DMA operation below fails cleanly).
 */
static struct device *vpu_compat_dev(void)
{
	static const char *const compat[] = {
		"mediatek,vpu_core0",
		"mediatek,vpu_core1",
		"mediatek,vpu_core2",
		NULL,
	};
	static struct device *cached;
	struct platform_device *pdev;
	struct device_node *np, *child;
	int i;

	if (cached)
		return cached;

	for (i = 0; compat[i]; i++) {
		np = of_find_compatible_node(NULL, NULL, compat[i]);
		/* the vendor nodes are children of an "ipu" mfd node */
		if (!np)
			np = of_find_compatible_node(NULL, NULL, "mediatek,ipu");
		if (!np) {
			struct device_node *root = of_find_node_by_path("/");

			for_each_child_of_node(root, child) {
				if (of_device_is_compatible(child,
							    "mediatek,ipu"))
					np = child;
			}
			of_node_put(root);
		}
		if (!np)
			continue;

		pdev = of_find_device_by_node(np);
		of_node_put(np);
		if (!pdev)
			continue;
		/* keep the reference: this is a singleton for the stack */
		cached = &pdev->dev;
		break;
	}

	if (!cached)
		vpu_compat_log_once("no VPU device in the device tree; "
				    "ION/M4U shims will fail with -ENODEV");
	return cached;
}

/* ------------------------------------------------------------------------ */
/* ION on dma-buf                                                           */
/* ------------------------------------------------------------------------ */

struct ion_client *ion_client_create(struct ion_device *dev, const char *name)
{
	struct ion_client *client = kzalloc(sizeof(*client), GFP_KERNEL);

	if (!client)
		return NULL;
	strscpy(client->name, name ? name : "vpu", sizeof(client->name));
	return client;
}

void ion_client_destroy(struct ion_client *client)
{
	kfree(client);
}

/*
 * Real: allocate with dma_alloc_coherent() on the VPU device, so the memory
 * is DMA-able and has a stable bus address.  There is no dma-heap kernel API
 * exported to modules in 6.18, hence dma_alloc_coherent() instead of
 * dma_heap_buffer_alloc().  The "reserve_iova_start/end" hint of the vendor
 * layer is ignored (see ion_kernel_ioctl).
 */
struct ion_handle *ion_alloc(struct ion_client *client, size_t len,
			     size_t align, unsigned int heap_mask,
			     unsigned int flags)
{
	struct device *dev = vpu_compat_dev();
	struct ion_handle *handle;
	void *cpu;
	dma_addr_t dma;

	if (!dev)
		return NULL;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return NULL;

	len = PAGE_ALIGN(len);
	cpu = dma_alloc_coherent(dev, len, &dma, GFP_KERNEL);
	if (!cpu) {
		kfree(handle);
		return NULL;
	}

	handle->dev = dev;
	handle->cpu = cpu;
	handle->dma = dma;
	handle->size = len;
	handle->heap_mask = heap_mask;
	return handle;
}

/* Real: dma_buf_get() gives exactly the refcounted handle ION gave. */
struct ion_handle *ion_import_dma_buf_fd(struct ion_client *client, int fd)
{
	struct ion_handle *handle;
	struct dma_buf *dmabuf;

	if (fd < 0)
		return ERR_PTR(-EINVAL);

	dmabuf = dma_buf_get(fd);
	if (IS_ERR(dmabuf))
		return ERR_CAST(dmabuf);

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle) {
		dma_buf_put(dmabuf);
		return ERR_PTR(-ENOMEM);
	}

	handle->dma_buf = dmabuf;
	handle->size = dmabuf->size;
	return handle;
}

struct ion_handle *ion_import_dma_buf(struct ion_client *client,
				      struct dma_buf *dmabuf)
{
	struct ion_handle *handle;

	if (!dmabuf)
		return ERR_PTR(-EINVAL);

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return ERR_PTR(-ENOMEM);

	get_dma_buf(dmabuf);
	handle->dma_buf = dmabuf;
	handle->size = dmabuf->size;
	return handle;
}

void ion_free(struct ion_client *client, struct ion_handle *handle)
{
	if (!handle || IS_ERR(handle))
		return;

	if (handle->dma_buf)
		dma_buf_put(handle->dma_buf);
	else if (handle->dev)
		dma_free_coherent(handle->dev, handle->size, handle->cpu,
				  handle->dma);

	kfree(handle);
}

/* Real: dma_buf_vmap() is the 6.18 spelling of ion_map_kernel(). */
void *ion_map_kernel(struct ion_client *client, struct ion_handle *handle)
{
	if (!handle || IS_ERR(handle))
		return NULL;

	if (!handle->dma_buf)
		return handle->cpu;	/* coherent allocation, always mapped */

	if (handle->cpu)
		return handle->cpu;	/* already mapped */

	if (dma_buf_vmap(handle->dma_buf, &handle->map))
		return NULL;

	handle->cpu = handle->map.vaddr;
	handle->is_vmapped = true;
	return handle->cpu;
}

void ion_unmap_kernel(struct ion_client *client, struct ion_handle *handle)
{
	if (!handle || IS_ERR(handle) || !handle->dma_buf)
		return;

	if (handle->is_vmapped) {
		dma_buf_vunmap(handle->dma_buf, &handle->map);
		handle->is_vmapped = false;
		handle->cpu = NULL;
	}
}

/*
 * Degraded: ION's ioctl multiplexer carried the multimedia config
 * (ION_MM_CONFIG_BUFFER_EXT) and the phys-address query (ION_SYS_GET_PHYS).
 * The config request only reserved an IOVA range in M4U's page table; the
 * mmap()ed buffers the VPU driver uses are imported through dma-buf and carry
 * no IOVA reservation here, so nothing is reserved and success is returned.
 * GET_PHYS answers from the dma_alloc_coherent() bus address, which is only
 * meaningful for the kernel-internal allocations made by vpu_alloc_shared_memory().
 */
int ion_kernel_ioctl(struct ion_client *client, unsigned int cmd,
		     unsigned long arg)
{
	struct ion_mm_data *mm_data;
	struct ion_sys_data *sys_data;

	switch (cmd) {
	case ION_CMD_MULTIMEDIA:
		mm_data = (struct ion_mm_data *)arg;
		if (!mm_data)
			return -EINVAL;
		/* ION_MM_CONFIG_BUFFER_EXT: nothing to reserve */
		return 0;
	case ION_CMD_SYSTEM:
		sys_data = (struct ion_sys_data *)arg;
		if (!sys_data)
			return -EINVAL;
		if (sys_data->sys_cmd == ION_SYS_GET_PHYS) {
			struct ion_handle *handle =
				sys_data->get_phys_param.kernel_handle;

			if (!handle || IS_ERR(handle))
				return -EINVAL;
			sys_data->get_phys_param.phy_addr = handle->dma;
			sys_data->get_phys_param.len = handle->size;
			return 0;
		}
		return 0;
	default:
		return -EINVAL;
	}
}

/* ------------------------------------------------------------------------ */
/* M4U on the generic IOMMU API                                             */
/* ------------------------------------------------------------------------ */

struct vpu_compat_map {
	unsigned int mva;
	size_t size;
};

struct m4u_client_t {
	struct device *dev;
	struct iommu_domain *domain;
	unsigned long iova_next;
	struct vpu_compat_map maps[VPU_COMPAT_MAX_MAPS];
	struct mutex lock;
};

struct m4u_client_t *m4u_create_client(void)
{
	struct m4u_client_t *client = kzalloc(sizeof(*client), GFP_KERNEL);

	if (!client)
		return NULL;

	mutex_init(&client->lock);
	client->dev = vpu_compat_dev();
	if (client->dev)
		client->domain = iommu_get_domain_for_dev(client->dev);

	if (!client->domain)
		vpu_compat_log_once("VPU device has no iommu domain; "
				    "m4u_alloc_mva() will fail (-ENODEV)");

	client->iova_next = VPU_COMPAT_IOVA_START;
	return client;
}

int m4u_destroy_client(struct m4u_client_t *client)
{
	int i;

	if (!client)
		return 0;

	for (i = 0; i < VPU_COMPAT_MAX_MAPS; i++) {
		if (!client->maps[i].size)
			continue;
		if (client->domain)
			iommu_unmap(client->domain, client->maps[i].mva,
				    PAGE_ALIGN(client->maps[i].size));
	}
	kfree(client);
	return 0;
}

/* Real (given an iommu domain): map the vendor's physical sg entry. */
int m4u_alloc_mva(struct m4u_client_t *client, int port,
		  unsigned long va, struct sg_table *sg_table,
		  unsigned int size, unsigned int prot, unsigned int flags,
		  unsigned int *pMva)
{
	phys_addr_t pa;
	unsigned long iova;
	size_t map_size;
	int iommu_prot = 0;
	int i, ret, slot = -1;

	if (!client || !sg_table || !sg_table->sgl || !pMva || !size)
		return -EINVAL;

	if (!client->domain || !client->dev)
		return -ENODEV;

	pa = sg_dma_address(sg_table->sgl);
	if (!pa)
		pa = sg_phys(sg_table->sgl);

	if (prot & M4U_PROT_READ)
		iommu_prot |= IOMMU_READ;
	if (prot & M4U_PROT_WRITE)
		iommu_prot |= IOMMU_WRITE;

	map_size = PAGE_ALIGN(size);

	mutex_lock(&client->lock);

	for (i = 0; i < VPU_COMPAT_MAX_MAPS; i++) {
		if (!client->maps[i].size) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		mutex_unlock(&client->lock);
		return -ENOMEM;
	}

	if ((flags & M4U_FLAGS_FIX_MVA) && va)
		iova = va;
	else
		iova = ALIGN(client->iova_next, PAGE_SIZE);

	if (iova + map_size > VPU_COMPAT_IOVA_END) {
		mutex_unlock(&client->lock);
		return -ENOMEM;
	}

	ret = iommu_map(client->domain, iova, pa, map_size, iommu_prot,
			GFP_KERNEL);
	if (ret) {
		mutex_unlock(&client->lock);
		pr_err("[vpu-compat] iommu_map(0x%lx <- 0x%pa, 0x%zx) failed %d\n",
		       iova, &pa, map_size, ret);
		return ret;
	}

	client->maps[slot].mva = (unsigned int)iova;
	client->maps[slot].size = size;
	client->iova_next = iova + map_size;
	mutex_unlock(&client->lock);

	*pMva = (unsigned int)iova;
	return 0;
}

int m4u_dealloc_mva(struct m4u_client_t *client, int port, unsigned int mva)
{
	int i, ret = -ENOENT;

	if (!client || !client->domain)
		return -ENODEV;

	mutex_lock(&client->lock);
	for (i = 0; i < VPU_COMPAT_MAX_MAPS; i++) {
		if (client->maps[i].mva != mva || !client->maps[i].size)
			continue;
		iommu_unmap(client->domain, mva,
			    PAGE_ALIGN(client->maps[i].size));
		client->maps[i].size = 0;
		ret = 0;
		break;
	}
	mutex_unlock(&client->lock);
	return ret;
}

int m4u_config_port(struct M4U_PORT_STRUCT *pM4uPort)
{
	/* vendor: program the per-port M4U SMI/LARB attributes; mainline has
	 * no equivalent register block in this driver, nothing to do. */
	return 0;
}

int m4u_cache_sync(struct m4u_client_t *client, int port,
		   unsigned long va, unsigned int size, unsigned int mva,
		   enum M4U_CACHE_SYNC_ENUM sync_type)
{
	struct device *dev = client ? client->dev : vpu_compat_dev();

	if (!dev)
		return -ENODEV;

	/* buffers reach the VPU through the DMA API; if one was mapped above,
	 * the attribute is already consistent for the device.  Do the cheap,
	 * correct thing for the CPU side. */
	switch (sync_type) {
	case M4U_CACHE_CLEAN_BY_RANGE:
	case M4U_CACHE_CLEAN_ALL:
		dma_wmb();
		break;
	default:
		dma_rmb();
		break;
	}
	return 0;
}

/* ------------------------------------------------------------------------ */
/* MediaTek IOMMU fault callback -> iommu_set_fault_handler()               */
/* ------------------------------------------------------------------------ */

struct vpu_compat_fault_cb {
	int port;
	mtk_iommu_fault_callback_t fn;
	void *data;
};

static struct vpu_compat_fault_cb vpu_fault_cbs[VPU_COMPAT_MAX_CB];
static DEFINE_MUTEX(vpu_fault_lock);

static int vpu_compat_fault_handler(struct iommu_domain *domain,
				    struct device *dev, unsigned long iova,
				    int flags, void *token)
{
	int i, ret = -ENOSYS;

	mutex_lock(&vpu_fault_lock);
	for (i = 0; i < VPU_COMPAT_MAX_CB; i++) {
		if (!vpu_fault_cbs[i].fn)
			continue;
		if (vpu_fault_cbs[i].fn(vpu_fault_cbs[i].port,
					(unsigned int)iova,
					vpu_fault_cbs[i].data) ==
		    MTK_IOMMU_CALLBACK_HANDLED) {
			ret = 0;
			break;
		}
	}
	mutex_unlock(&vpu_fault_lock);
	return ret;
}

int mtk_iommu_register_fault_callback(int port,
				      mtk_iommu_fault_callback_t fn,
				      void *cb_data)
{
	struct device *dev = vpu_compat_dev();
	struct iommu_domain *domain;
	int i, slot = -1;

	if (!dev)
		return -ENODEV;

	domain = iommu_get_domain_for_dev(dev);
	if (!domain)
		return -ENODEV;

	mutex_lock(&vpu_fault_lock);
	for (i = 0; i < VPU_COMPAT_MAX_CB; i++) {
		if (!vpu_fault_cbs[i].fn) {
			slot = i;
			break;
		}
	}
	if (slot >= 0) {
		vpu_fault_cbs[slot].port = port;
		vpu_fault_cbs[slot].fn = fn;
		vpu_fault_cbs[slot].data = cb_data;
		iommu_set_fault_handler(domain, vpu_compat_fault_handler, NULL);
	}
	mutex_unlock(&vpu_fault_lock);

	return slot < 0 ? -ENOMEM : 0;
}

int mtk_iommu_unregister_fault_callback(int port)
{
	int i;

	mutex_lock(&vpu_fault_lock);
	for (i = 0; i < VPU_COMPAT_MAX_CB; i++) {
		if (vpu_fault_cbs[i].port == port)
			memset(&vpu_fault_cbs[i], 0, sizeof(vpu_fault_cbs[i]));
	}
	mutex_unlock(&vpu_fault_lock);
	return 0;
}

/* m4u_* fault callbacks are the CONFIG_MTK_M4U flavour of the same thing. */
int m4u_register_fault_callback(int port, m4u_fault_callback_t *fn, void *data)
{
	return mtk_iommu_register_fault_callback(port,
			(mtk_iommu_fault_callback_t)fn, data);
}

int m4u_unregister_fault_callback(int port)
{
	return mtk_iommu_unregister_fault_callback(port);
}

/* ------------------------------------------------------------------------ */
/* wakeup_source (wakelock) for embedded vendor structs                     */
/* ------------------------------------------------------------------------ */

#define VPU_COMPAT_MAX_WS	8

struct vpu_compat_ws {
	void *key;			/* vendor's embedded struct wakeup_source */
	struct wakeup_source *ws;	/* really registered one */
};

static struct vpu_compat_ws vpu_ws_table[VPU_COMPAT_MAX_WS];
static DEFINE_MUTEX(vpu_ws_lock);

/* vendor: wakeup_source_init(&embedded_ws, name); returns nothing useful */
int vpu_compat_wakeup_source_init(void *key, const char *name)
{
	struct wakeup_source *ws;
	int i, slot = -1;

	if (!key)
		return -EINVAL;

	ws = wakeup_source_register(NULL, name);
	if (!ws)
		return -ENOMEM;

	mutex_lock(&vpu_ws_lock);
	for (i = 0; i < VPU_COMPAT_MAX_WS; i++) {
		if (vpu_ws_table[i].key == key) {	/* re-init: replace */
			slot = i;
			break;
		}
		if (!vpu_ws_table[i].key && slot < 0)
			slot = i;
	}
	if (slot < 0) {
		mutex_unlock(&vpu_ws_lock);
		wakeup_source_unregister(ws);
		return -ENOMEM;
	}
	if (vpu_ws_table[slot].ws)
		wakeup_source_unregister(vpu_ws_table[slot].ws);
	vpu_ws_table[slot].key = key;
	vpu_ws_table[slot].ws = ws;
	mutex_unlock(&vpu_ws_lock);
	return 0;
}

void vpu_compat_wakeup_source_destroy(void *key)
{
	struct wakeup_source *ws = NULL;
	int i;

	mutex_lock(&vpu_ws_lock);
	for (i = 0; i < VPU_COMPAT_MAX_WS; i++) {
		if (vpu_ws_table[i].key != key)
			continue;
		ws = vpu_ws_table[i].ws;
		vpu_ws_table[i].key = NULL;
		vpu_ws_table[i].ws = NULL;
		break;
	}
	mutex_unlock(&vpu_ws_lock);

	if (ws)
		wakeup_source_unregister(ws);
}

static struct wakeup_source *vpu_compat_ws_lookup(void *key)
{
	struct wakeup_source *ws = NULL;
	int i;

	mutex_lock(&vpu_ws_lock);
	for (i = 0; i < VPU_COMPAT_MAX_WS; i++) {
		if (vpu_ws_table[i].key == key) {
			ws = vpu_ws_table[i].ws;
			break;
		}
	}
	mutex_unlock(&vpu_ws_lock);
	return ws;
}

void vpu_compat_pm_stay_awake(void *key)
{
	struct wakeup_source *ws = vpu_compat_ws_lookup(key);

	if (ws)
		__pm_stay_awake(ws);
	else
		vpu_compat_log_once("__pm_stay_awake() on an uninitialised "
				    "wakeup source; wakelock not held");
}

void vpu_compat_pm_relax(void *key)
{
	struct wakeup_source *ws = vpu_compat_ws_lookup(key);

	if (ws)
		__pm_relax(ws);
}
