/* SPDX-License-Identifier: GPL-2.0 */
/* Flat-tree helpers for the optional firmware framebuffer boot console. */
#include <linux/libfdt.h>
#include <linux/of_fdt.h>

struct early_fb_range {
	u64 start, size;
};

static bool __init early_fb_string(const void *fdt, int node, const char *prop,
				   const char *value)
{
	int len;
	const char *p = fdt_getprop(fdt, node, prop, &len);

	return p && len == strlen(value) + 1 && !memcmp(p, value, len);
}

static bool __init early_fb_available(const void *fdt, int node)
{
	return !fdt_getprop(fdt, node, "status", NULL) ||
		early_fb_string(fdt, node, "status", "ok") ||
		early_fb_string(fdt, node, "status", "okay");
}

static bool __init early_fb_u32(const void *fdt, int node, const char *name, u32 *value)
{
	int len;
	const fdt32_t *p = fdt_getprop(fdt, node, name, &len);

	if (!p || len != sizeof(*p))
		return false;
	*value = fdt32_ld(p);
	return true;
}

static u64 __init early_fb_cells(const fdt32_t *p, unsigned int count)
{
	return count == 1 ? fdt32_ld(p) : (u64)fdt32_ld(p) << 32 | fdt32_ld(p + 1);
}

/* These two top-level buses describe CPU physical addresses. No translations. */
static bool __init early_fb_bus(const void *fdt, int bus, u32 *ac, u32 *sc)
{
	return early_fb_u32(fdt, bus, "#address-cells", ac) &&
		early_fb_u32(fdt, bus, "#size-cells", sc) &&
		(*ac == 1 || *ac == 2) && (*sc == 1 || *sc == 2);
}

static bool __init early_fb_range(const fdt32_t *p, u32 ac, u32 sc,
				  struct early_fb_range *range)
{
	range->start = early_fb_cells(p, ac);
	range->size = early_fb_cells(p + ac, sc);
	return range->size && range->start <= U64_MAX - range->size;
}

static bool __init early_fb_reg(const void *fdt, int bus, int node,
				struct early_fb_range *range)
{
	u32 ac, sc;
	int len;
	const fdt32_t *p = fdt_getprop(fdt, node, "reg", &len);

	return p && early_fb_bus(fdt, bus, &ac, &sc) &&
		len == (ac + sc) * sizeof(*p) && early_fb_range(p, ac, sc, range);
}

static bool __init early_fb_reserved(const void *fdt, const struct early_fb_range *fb)
{
	int mem = fdt_path_offset(fdt, "/reserved-memory");
	struct early_fb_range pool;
	bool found = false;
	int node, len;
	u32 ac, sc;

	if (mem < 0 || !early_fb_available(fdt, mem) ||
	    !fdt_getprop(fdt, mem, "ranges", &len) || len ||
	    !early_fb_bus(fdt, mem, &ac, &sc))
		return false;
	fdt_for_each_subnode(node, fdt, mem) {
		const fdt32_t *p = fdt_getprop(fdt, node, "reg", &len);
		int cells = ac + sc;

		if (!early_fb_available(fdt, node) || !p)
			continue;
		if (len % (cells * sizeof(*p)))
			return false;
		for (; len; len -= cells * sizeof(*p), p += cells) {
			if (!early_fb_range(p, ac, sc, &pool))
				continue;
			if (fb->start >= pool.start + pool.size ||
			    pool.start >= fb->start + fb->size)
				continue;
			if (found || fb->start < pool.start ||
			    fb->start + fb->size > pool.start + pool.size ||
			    !fdt_getprop(fdt, node, "no-map", NULL) ||
			    fdt_getprop(fdt, node, "reusable", NULL))
				return false;
			found = true;
		}
	}
	return found;
}

static int __init early_fb_from_fdt(const void *fdt, struct screen_info *si, u64 *base)
{
	int chosen, node, active = -1, len;
	u32 width, height, stride;
	struct early_fb_range fb;

	if (!fdt || fdt_check_header(fdt))
		return -ENODEV;
	chosen = fdt_path_offset(fdt, "/chosen");
	if (chosen < 0 || !early_fb_available(fdt, chosen))
		return -ENODEV;
	if (fdt_getprop(fdt, chosen, "ranges", &len) && len)
		return -EINVAL;
	fdt_for_each_subnode(node, fdt, chosen) {
		if (fdt_node_check_compatible(fdt, node, "simple-framebuffer") ||
		    !early_fb_available(fdt, node))
			continue;
		if (active >= 0)
			return -EINVAL;
		active = node;
	}
	if (active < 0)
		return -ENODEV;

	/* A memory-region phandle overrides reg in simpledrm. Accept only reg
	 * so the boot console and the later DRM driver select the same buffer.
	 */
	if (fdt_getprop(fdt, active, "memory-region", NULL) ||
	    !early_fb_reg(fdt, chosen, active, &fb) || !IS_ALIGNED(fb.start, 4) ||
	    !early_fb_reserved(fdt, &fb) ||
	    !early_fb_u32(fdt, active, "width", &width) ||
	    !early_fb_u32(fdt, active, "height", &height) ||
	    !early_fb_u32(fdt, active, "stride", &stride) ||
	    !width || width > 8192 || !height || height > 8192 ||
	    stride < width * 4 || stride > U16_MAX || !IS_ALIGNED(stride, 4) ||
	    (u64)stride * height > fb.size ||
	    !(early_fb_string(fdt, active, "format", "x8r8g8b8") ||
	      early_fb_string(fdt, active, "format", "x8b8g8r8")))
		return -EINVAL;

	si->lfb_width = width;
	si->lfb_height = height;
	si->lfb_linelength = stride;
	si->lfb_size = stride * height;
	*base = fb.start;
	return 0;
}
