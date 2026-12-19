// SPDX-License-Identifier: GPL-2.0-only
/* SMCInvoke memory object and SHM bridge protocol for HLOS-owned QSEE heaps. */
#include <linux/dma-mapping.h>
#include <linux/firmware/qcom/qtee_heap.h>
#include <linux/slab.h>

#include "mem-object.h"
#include "si_core.h"

#define OBJECT_OP_MAP_REGION_SHM 0
#define CACHE_NS_CACHED 0x10000000U

struct shm_descriptor {
	u64 phys;
	u64 length;
	u32 perms;
	u32 reserved;
};

struct mem_object {
	struct si_object object;
	struct dma_buf *buf;
	struct dma_buf_attachment *attachment;
	struct sg_table *sgt;
	phys_addr_t phys;
	void (*release)(void *);
	void *private;
};

static struct device *mem_dev;
static struct si_object primordial;
static struct si_object_operations mem_ops;

static struct mem_object *to_mem(struct si_object *obj)
{
	return container_of(obj, struct mem_object, object);
}

int is_mem_object(struct si_object *obj)
{
	return typeof_si_object(obj) == SI_OT_CB_OBJECT && obj->ops == &mem_ops;
}

struct dma_buf *mem_object_to_dma_buf(struct si_object *obj)
{
	return is_mem_object(obj) ? to_mem(obj)->buf : ERR_PTR(-EINVAL);
}

static void write_descriptor(struct si_buffer *out, struct mem_object *mem)
{
	struct shm_descriptor desc = {
		.phys = mem->phys,
		.length = mem->buf->size,
		.perms = CACHE_NS_CACHED | QCOM_SCM_PERM_RW,
	};

	memcpy(out->addr, &desc, sizeof(desc));
	out->size = sizeof(desc);
}

static unsigned long mem_prepare(struct si_object *obj, struct si_arg args[])
{
	if (get_async_proto_version() < SMCINVOKE_MIN_ASYNC_VERSION ||
	    args[0].b.size < sizeof(struct shm_descriptor))
		return SI_OBJECT_OP_NO_OP;
	write_descriptor(&args[0].b, to_mem(obj));
	get_si_object(obj);
	args[1].o = obj;
	return OBJECT_OP_AUTO_MAP_SHM;
}

static void mem_release(struct si_object *obj)
{
	struct mem_object *mem = to_mem(obj);

	qcom_qtee_heap_unshare(mem->buf);
	dma_buf_unmap_attachment_unlocked(mem->attachment, mem->sgt, DMA_BIDIRECTIONAL);
	dma_buf_detach(mem->buf, mem->attachment);
	if (mem->release)
		mem->release(mem->private);
	dma_buf_put(mem->buf);
	kfree(mem);
}

static int mem_dispatch(unsigned int ctx, struct si_object *obj,
			unsigned long op, struct si_arg args[])
{
	return -EOPNOTSUPP;
}

static struct si_object_operations mem_ops = {
	.dispatch = mem_dispatch,
	.release = mem_release,
	.prepare = mem_prepare,
};

struct si_object *init_si_mem_object_user(struct dma_buf *buf,
					void (*release)(void *), void *private)
{
	struct mem_object *mem;

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	if (!mem)
		return NULL_SI_OBJECT;
	mem->attachment = dma_buf_attach(buf, mem_dev);
	if (IS_ERR(mem->attachment))
		goto free;
	mem->sgt = dma_buf_map_attachment_unlocked(mem->attachment, DMA_BIDIRECTIONAL);
	if (IS_ERR(mem->sgt))
		goto detach;
	if (mem->sgt->nents != 1 || sg_dma_len(mem->sgt->sgl) != buf->size)
		goto unmap;
	if (qcom_qtee_heap_share(buf, &mem->phys))
		goto unmap;
	/* QTEE receives a physical address, not an IOVA or a bounce buffer. */
	if (sg_dma_address(mem->sgt->sgl) != mem->phys ||
	    init_si_object_user(&mem->object, SI_OT_CB_OBJECT, &mem_ops, "qsee-dmabuf"))
		goto unshare;
	get_dma_buf(buf);
	mem->buf = buf;
	mem->release = release;
	mem->private = private;
	return &mem->object;

unshare:
	qcom_qtee_heap_unshare(buf);
unmap:
	dma_buf_unmap_attachment_unlocked(mem->attachment, mem->sgt, DMA_BIDIRECTIONAL);
detach:
	dma_buf_detach(buf, mem->attachment);
free:
	kfree(mem);
	return NULL_SI_OBJECT;
}

static int supports_map(unsigned long op)
{
	return op == OBJECT_OP_MAP_REGION_SHM;
}

static int map_region(unsigned int ctx, struct si_object *root, unsigned long op,
		      struct si_arg args[])
{
	int i;

	if (supports_map(op) && size_of_arg(args) == 3 &&
	    args[0].type == SI_AT_OB && args[0].b.size >= sizeof(struct shm_descriptor) &&
	    args[1].type == SI_AT_IO && is_mem_object(args[1].o) &&
	    args[2].type == SI_AT_OO) {
		write_descriptor(&args[0].b, to_mem(args[1].o));
		args[2].o = args[1].o;
		return 0;
	}

	for (i = 0; args[i].type != SI_AT_END; i++)
		if (args[i].type == SI_AT_IO)
			put_si_object(args[i].o);
	return -EINVAL;
}

static struct si_object_operations primordial_ops = {
	.op_supported = supports_map,
	.dispatch = map_region,
};

int mem_object_init(struct platform_device *pdev)
{
	int ret;

	ret = init_si_object_user(&primordial, SI_OT_ROOT, &primordial_ops, "shm-bridge");
	if (!ret)
		mem_dev = &pdev->dev;
	return ret;
}
