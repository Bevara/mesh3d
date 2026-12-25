/*
 *  The ZIP packages of 3MF and USDZ: stored and deflated entries, ZIP64.
 */

#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"
#include "mesh_zip.h"

static unsigned int u16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static double u32(const unsigned char *p) { return u16(p) + 65536.0 * u16(p + 2); }
static double u64(const unsigned char *p) { return u32(p) + 4294967296.0 * u32(p + 4); }

int mesh_zip_open(Zip *z, const unsigned char *data, size_t size)
{
	size_t i, at;
	double count, start;
	memset(z, 0, sizeof(*z));
	z->data = data;
	z->size = size;
	if (size < 22)
		return MESH_ERR_BITSTREAM;
	/* the directory is found from the end, before a comment of 64 kB at most */
	for (i = size - 22;; i--)
	{
		if (memcmp(data + i, "PK\5\6", 4) == 0)
			break;
		if (!i || size - i > 22 + 65535)
			return MESH_ERR_BITSTREAM;
	}
	count = u16(data + i + 10);
	start = u32(data + i + 16);
	if ((count == 65535 || start == 4294967295.0) && i >= 20 && memcmp(data + i - 20, "PK\6\7", 4) == 0)
	{
		double r = u64(data + i - 12);
		if (r + 56 > (double)size || memcmp(data + (size_t)r, "PK\6\6", 4) != 0)
			return MESH_ERR_BITSTREAM;
		count = u64(data + (size_t)r + 32);
		start = u64(data + (size_t)r + 48);
	}
	if (start > (double)size)
		return MESH_ERR_BITSTREAM;
	at = (size_t)start;
	while (z->n < count)
	{
		const unsigned char *h = data + at, *x;
		ZipEntry *e;
		size_t len, extra, comment;
		int err;
		if (size - at < 46 || memcmp(h, "PK\1\2", 4) != 0)
			return MESH_ERR_BITSTREAM;
		len = u16(h + 28);
		extra = u16(h + 30);
		comment = u16(h + 32);
		if (size - at - 46 < len + extra + comment)
			return MESH_ERR_BITSTREAM;
		err = mesh_grow((void **)&z->e, &z->cap, z->n, 1, sizeof(ZipEntry));
		if (err != MESH_OK)
			return err;
		e = &z->e[z->n++];
		e->flags = u16(h + 8);
		e->method = u16(h + 10);
		e->csize = u32(h + 20);
		e->usize = u32(h + 24);
		e->offset = u32(h + 42);
		e->name = (const char *)h + 46;
		e->len = len;
		/* the zip64 field holds, in this order, the values that are at their
		 * maximum in the header */
		for (x = h + 46 + len; extra >= 4 && extra - 4 >= u16(x + 2);)
		{
			size_t n = u16(x + 2);
			if (u16(x) == 1)
			{
				const unsigned char *q = x + 4, *qe = q + n;
				if (e->usize == 4294967295.0 && qe - q >= 8)
				{
					e->usize = u64(q);
					q += 8;
				}
				if (e->csize == 4294967295.0 && qe - q >= 8)
				{
					e->csize = u64(q);
					q += 8;
				}
				if (e->offset == 4294967295.0 && qe - q >= 8)
					e->offset = u64(q);
			}
			extra -= 4 + n;
			x += 4 + n;
		}
		at += 46 + len + u16(h + 30) + comment;
	}
	return MESH_OK;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Part names are compared without case, and written with a slash in front. */
const ZipEntry *mesh_zip_find(const Zip *z, const char *name, size_t len)
{
	size_t i, k;
	while (len && *name == '/')
	{
		name++;
		len--;
	}
	for (i = 0; i < z->n; i++)
	{
		if (z->e[i].len != len)
			continue;
		for (k = 0; k < len && lower(z->e[i].name[k]) == lower(name[k]); k++)
			;
		if (k == len)
			return &z->e[i];
	}
	return NULL;
}

int mesh_zip_read(const Zip *z, const ZipEntry *e, unsigned char **out, size_t *size)
{
	const unsigned char *h;
	size_t at, n;
	*out = NULL;
	if (e->flags & 1)
		return MESH_ERR_VARIANT;
	if (e->offset + 30 > (double)z->size)
		return MESH_ERR_BITSTREAM;
	h = z->data + (size_t)e->offset;
	if (memcmp(h, "PK\3\4", 4) != 0)
		return MESH_ERR_BITSTREAM;
	at = (size_t)e->offset + 30 + u16(h + 26) + u16(h + 28);
	/* deflate cannot do better than 1032 to 1: the size announced is checked
	 * before it is allocated */
	if (at > z->size || e->csize > (double)(z->size - at) || e->usize > e->csize * 1032 + 64 || e->usize > 1.5e9)
		return MESH_ERR_BITSTREAM;
	n = (size_t)e->usize;
	*out = malloc(n + 1);
	if (!*out)
		return MESH_ERR_MEMORY;
	if (e->method == 0 && e->csize == e->usize)
		memcpy(*out, z->data + at, n);
	else if (e->method != 8 || mesh_inflate(*out, n, z->data + at, (size_t)e->csize) != (long)n)
	{
		free(*out);
		*out = NULL;
		return e->method == 8 || e->method == 0 ? MESH_ERR_BITSTREAM : MESH_ERR_VARIANT;
	}
	(*out)[n] = 0;
	*size = n;
	return MESH_OK;
}
