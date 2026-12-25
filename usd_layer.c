/*
 *  The files of USD scenes - see usd_layer.h.
 *
 *  Crate files are read from version 0.4 on (2017). Only the types that a drawing
 *  needs are decoded; the others give an empty value.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "usd_layer.h"

/* ------------------------------------------------------------------------- */
/* Memory                                                                    */
/* ------------------------------------------------------------------------- */

#define MAX_MEMORY ((size_t)768 << 20)
#define MAX_WORK 8e9
#define BLOCK ((size_t)64 << 10)

struct UsdBlock
{
	UsdBlock *prev;
	size_t size, used;
	double align;
};

void *usd_alloc(UsdArena *a, size_t count, size_t item)
{
	size_t n;
	void *p;
	if (a->err != MESH_OK)
		return NULL;
	if (item && count > MAX_MEMORY / item)
	{
		a->err = MESH_ERR_MEMORY;
		return NULL;
	}
	n = (count * item + 15) & ~(size_t)15;
	a->work += (double)n + 16;
	if (a->work > MAX_WORK)
	{
		a->err = MESH_ERR_MEMORY;
		return NULL;
	}
	if (!a->last || a->last->size - a->last->used < n)
	{
		const size_t size = n > BLOCK ? n : BLOCK;
		UsdBlock *b = a->total + size > MAX_MEMORY ? NULL : malloc(sizeof(UsdBlock) + size);
		if (!b)
		{
			a->err = MESH_ERR_MEMORY;
			return NULL;
		}
		b->prev = a->last;
		b->size = size;
		b->used = 0;
		a->last = b;
		a->total += size;
	}
	p = (unsigned char *)(a->last + 1) + a->last->used;
	a->last->used += n;
	memset(p, 0, n);
	return p;
}

UsdMark usd_mark(const UsdArena *a)
{
	UsdMark m;
	m.block = a->last;
	m.used = a->last ? a->last->used : 0;
	return m;
}

void usd_release(UsdArena *a, UsdMark mark)
{
	while (a->last && a->last != mark.block)
	{
		UsdBlock *b = a->last;
		a->last = b->prev;
		a->total -= b->size;
		free(b);
	}
	if (a->last)
		a->last->used = mark.used;
}

static char *copy_text(UsdArena *a, const char *s, size_t n)
{
	char *r = usd_alloc(a, n + 1, 1);
	if (r)
		memcpy(r, s, n);
	return r;
}

/* ------------------------------------------------------------------------- */
/* The tree                                                                  */
/* ------------------------------------------------------------------------- */

static void adopt(UsdNode *parent, UsdNode *n)
{
	n->parent = parent;
	if (parent->last)
		parent->last->next = n;
	else
		parent->child = n;
	parent->last = n;
}

UsdNode *usd_child(const UsdNode *n, UsdNodeKind kind, const char *name)
{
	UsdNode *c;
	for (c = n->child; c; c = c->next)
		if (c->kind == kind && c->has_spec && strcmp(c->name, name) == 0)
			return c;
	return NULL;
}

static const UsdField *find_field(const UsdNode *n, const char *name)
{
	size_t i;
	for (i = 0; i < n->nfield; i++)
		if (strcmp(n->field[i].name, name) == 0)
			return &n->field[i];
	return NULL;
}

int usd_has_field(const UsdNode *n, const char *name) { return find_field(n, name) != NULL; }

/* ------------------------------------------------------------------------- */
/* Crate files                                                               */
/* ------------------------------------------------------------------------- */

static unsigned int u16(const unsigned char *p) { return p[0] | (unsigned int)p[1] << 8; }
static unsigned int u32(const unsigned char *p) { return u16(p) | u16(p + 2) << 16; }
static unsigned long long u64(const unsigned char *p) { return u32(p) | (unsigned long long)u32(p + 4) << 32; }

static float f32(const unsigned char *p)
{
	const unsigned int u = u32(p);
	float f;
	memcpy(&f, &u, 4);
	return f;
}

static double f64(const unsigned char *p)
{
	const unsigned long long u = u64(p);
	double d;
	memcpy(&d, &u, 8);
	return d;
}

static double f16(const unsigned char *p)
{
	const unsigned int u = u16(p), e = u >> 10 & 31, m = u & 1023;
	const double v = e == 31 ? (m ? NAN : INFINITY) : e ? ldexp(1024 + m, (int)e - 25) : ldexp(m, -24);
	return u & 0x8000 ? -v : v;
}

/* n bytes at an offset of the file, or NULL */
static const unsigned char *at(const UsdLayer *l, unsigned long long offset, unsigned long long n)
{
	return offset > l->size || n > l->size - offset ? NULL : l->data + offset;
}

/* One block of LZ4; returns the bytes written, or -1. */
static long lz4(const unsigned char *in, size_t n, unsigned char *out, size_t cap)
{
	size_t i = 0, o = 0;
	while (i < n)
	{
		const unsigned int token = in[i++];
		size_t len = token >> 4, back;
		if (len == 15)
			do
			{
				if (i >= n)
					return -1;
				len += in[i];
			} while (in[i++] == 255);
		if (len > n - i || len > cap - o)
			return -1;
		memcpy(out + o, in + i, len);
		i += len;
		o += len;
		if (i == n)
			break;
		if (n - i < 2)
			return -1;
		back = u16(in + i);
		i += 2;
		len = (token & 15) + 4;
		if (len == 19)
			do
			{
				if (i >= n)
					return -1;
				len += in[i];
			} while (in[i++] == 255);
		if (!back || back > o || len > cap - o)
			return -1;
		for (; len; len--, o++)
			out[o] = out[o - back];
	}
	return (long)o;
}

/* The blocks that USD puts around LZ4: how many there are, then their sizes. */
static long unpack(const unsigned char *in, size_t n, unsigned char *out, size_t cap)
{
	size_t o = 0;
	int blocks;
	if (!n)
		return -1;
	blocks = *in++;
	n--;
	if (!blocks)
		return lz4(in, n, out, cap);
	while (blocks--)
	{
		size_t size;
		long r;
		if (n < 4 || (size = u32(in)) > n - 4)
			return -1;
		r = lz4(in + 4, size, out + o, cap - o);
		if (r < 0)
			return -1;
		o += (size_t)r;
		in += 4 + size;
		n -= 4 + size;
	}
	return (long)o;
}

static long long sign_extend(unsigned long long v, int bytes)
{
	const unsigned long long s = 1ULL << (bytes * 8 - 1);
	return (long long)((v ^ s) - s);
}

static long long little(const unsigned char *p, int bytes)
{
	return sign_extend(bytes == 1 ? p[0] : bytes == 2 ? u16(p) : bytes == 4 ? u32(p) : u64(p), bytes);
}

/* Compressed integers, 4 or 8 bytes wide, preceded by their size: differences
 * coded on two bits, one of which is the most frequent. *offset moves after
 * them. */
static long long *integers(UsdLayer *l, unsigned long long *offset, unsigned long long count, int width)
{
	const unsigned char *in = at(l, *offset, 8), *codes, *p, *end;
	unsigned long long size, i;
	const size_t most = 1 + (size_t)width;
	unsigned char *buf;
	long long *out, common, v = 0;
	long n;
	UsdMark mark;

	if (!in || (size = u64(in)) > l->size || !(in = at(l, *offset + 8, size)))
		goto bad;
	*offset += 8 + size;
	/* LZ4 cannot do better than 255 to 1, and a code is a quarter of a byte */
	if (count / 4 > size * 256)
		goto bad;
	out = usd_alloc(l->arena, (size_t)count, sizeof(*out));
	if (!out || !count)
		return out;
	mark = usd_mark(l->arena);
	buf = usd_alloc(l->arena, (size_t)count * most + 16, 1);
	if (!buf)
		return NULL;
	n = unpack(in, (size_t)size, buf, (size_t)count * most + 16);
	if (n < width || (unsigned long long)(n - width) < (count * 2 + 7) / 8)
		goto bad;
	common = little(buf, width);
	codes = buf + width;
	p = codes + (count * 2 + 7) / 8;
	end = buf + n;
	for (i = 0; i < count; i++)
	{
		const int code = codes[i / 4] >> (i % 4 * 2) & 3;
		long long d = common;
		if (code)
		{
			const int bytes = width == 8 ? 1 << code : 1 << (code - 1);
			if (end - p < bytes)
				goto bad;
			d = little(p, bytes);
			p += bytes;
		}
		v = (long long)((unsigned long long)v + (unsigned long long)d);
		out[i] = width == 4 ? sign_extend((unsigned long long)v & 0xffffffffu, 4) : v;
	}
	usd_release(l->arena, mark);
	return out;
bad:
	if (l->arena->err == MESH_OK)
		l->arena->err = MESH_ERR_BITSTREAM;
	return NULL;
}

static const char *token(const UsdLayer *l, unsigned long long i) { return i < l->ntoken ? l->token[i] : ""; }
static const char *string(const UsdLayer *l, unsigned long long i) { return i < l->nstring ? token(l, u32(l->string + i * 4)) : ""; }

/* The path of a node, written out. */
static const char *path_text(UsdLayer *l, unsigned long long index)
{
	const UsdNode *n;
	size_t len = 0, k;
	char *s;
	int depth = 0;
	if (index >= l->npath || !l->path[index])
		return "";
	if (l->path[index] == l->root)
		return "/";
	for (n = l->path[index]; n && n != l->root; n = n->parent)
	{
		len += strlen(n->name) + 1;
		if (++depth > 4096)
			return "";
	}
	s = usd_alloc(l->arena, len + 1, 1);
	if (!s)
		return "";
	for (n = l->path[index]; n && n != l->root; n = n->parent)
	{
		k = strlen(n->name);
		len -= k;
		memcpy(s + len, n->name, k);
		/* a variant follows its prim without a separator, and so does what it holds */
		if (n->kind != USD_VARIANT && !(n->parent && n->parent->kind == USD_VARIANT && n->kind == USD_PRIM))
			s[--len] = n->kind == USD_PROPERTY ? '.' : '/';
	}
	return s + len;
}

enum
{
	T_BOOL = 1, T_UCHAR, T_INT, T_UINT, T_INT64, T_UINT64, T_HALF, T_FLOAT, T_DOUBLE, T_STRING, T_TOKEN, T_ASSET,
	T_MATRIX2, T_MATRIX3, T_MATRIX4, T_QUATD, T_QUATF, T_QUATH, T_VEC2D, T_VEC2F, T_VEC2H, T_VEC2I, T_VEC3D, T_VEC3F,
	T_VEC3H, T_VEC3I, T_VEC4D, T_VEC4F, T_VEC4H, T_VEC4I, T_DICTIONARY, T_TOKEN_OP, T_STRING_OP, T_PATH_OP, T_REFERENCE_OP,
	T_PATHS = 40, T_TOKENS, T_SPECIFIER, T_SELECTION = 45, T_SAMPLES, T_PAYLOAD, T_STRINGS = 50, T_BLOCK, T_PAYLOAD_OP = 55,
	T_TIMECODE
};

/* The numbers a type is made of: b(yte), i(nt), u(nsigned), l(ong), h(alf),
 * f(loat), d(ouble). */
static int number_type(int type, char *base)
{
	static const char bases[] = "\0bbiulLhfd";
	*base = 0;
	if (type >= T_BOOL && type <= T_DOUBLE)
	{
		*base = bases[type];
		return 1;
	}
	if (type == T_TIMECODE)
	{
		*base = 'd';
		return 1;
	}
	if (type >= T_MATRIX2 && type <= T_MATRIX4)
	{
		*base = 'd';
		return (type - T_MATRIX2 + 2) * (type - T_MATRIX2 + 2);
	}
	if (type >= T_QUATD && type <= T_QUATH)
	{
		*base = "dfh"[type - T_QUATD];
		return 4;
	}
	if (type >= T_VEC2D && type <= T_VEC4I)
	{
		*base = "dfhi"[(type - T_VEC2D) % 4];
		return 2 + (type - T_VEC2D) / 4;
	}
	return 0;
}

static int size_of(char base) { return base == 'b' ? 1 : base == 'h' ? 2 : base == 'd' || base == 'l' || base == 'L' ? 8 : 4; }

static double number(const unsigned char *p, char base)
{
	switch (base)
	{
	case 'b': return p[0];
	case 'i': return (double)little(p, 4);
	case 'u': return u32(p);
	case 'l': return (double)little(p, 8);
	case 'L': return (double)u64(p);
	case 'h': return f16(p);
	case 'f': return f32(p);
	default: return f64(p);
	}
}

/* GF_Quat keeps the real part last. */
static void real_first(UsdValue *v)
{
	size_t i;
	for (i = 0; i < v->count; i++)
	{
		double *q = v->num + i * 4, r = q[3];
		q[3] = q[2];
		q[2] = q[1];
		q[1] = q[0];
		q[0] = r;
	}
}

static int bad(UsdLayer *l)
{
	if (l->arena->err == MESH_OK)
		l->arena->err = MESH_ERR_BITSTREAM;
	return 0;
}

static int read_numbers(UsdLayer *l, UsdValue *v, int type, unsigned long long payload, int array, int inlined, int compressed)
{
	char base;
	const int comps = number_type(type, &base), size = size_of(base);
	unsigned long long count = 1, i, offset = payload;
	const unsigned char *p;

	v->comps = comps;
	v->is_array = array;
	if (inlined)
	{
		unsigned char b[8];
		for (i = 0; i < 8; i++)
			b[i] = (unsigned char)(payload >> (i * 8));
		v->num = usd_alloc(l->arena, (size_t)comps, sizeof(double));
		if (!v->num)
			return 0;
		if (type >= T_MATRIX2 && type <= T_MATRIX4)
			for (i = 0; (int)(i * i) < comps; i++)
				v->num[i * (unsigned long long)(type - T_MATRIX2 + 3)] = (signed char)b[i];
		else if (comps > 1 && type != T_VEC2H)
			for (i = 0; (int)i < comps; i++)
				v->num[i] = (signed char)b[i];
		else
			for (i = 0; (int)i < comps; i++)
				v->num[i] = base == 'd' ? f32(b) : base == 'l' ? (double)little(b, 4) : base == 'L' ? u32(b) : number(b + i * (unsigned)size, base);
		v->count = 1;
		v->kind = USD_NUMBERS;
		return 1;
	}
	if (array)
	{
		if (!payload)
		{
			v->kind = USD_NUMBERS;
			return 1;
		}
		if (l->version < 0x500)
			offset += 4;
		p = at(l, offset, l->version < 0x700 ? 4 : 8);
		if (!p)
			return bad(l);
		count = l->version < 0x700 ? u32(p) : u64(p);
		offset += l->version < 0x700 ? 4 : 8;
	}
	/* (the small arrays are never compressed) */
	if (compressed && array && count >= 16 && comps == 1)
	{
		long long *x;
		if (count > (unsigned long long)l->size * 1024)
			return bad(l);
		v->num = usd_alloc(l->arena, (size_t)count, sizeof(double));
		if (!v->num)
			return 0;
		if (base == 'i' || base == 'u' || base == 'l' || base == 'L')
		{
			x = integers(l, &offset, count, size);
			for (i = 0; x && i < count; i++)
				v->num[i] = base == 'u' ? (double)(x[i] & 0xffffffffLL) : base == 'L' ? (double)(unsigned long long)x[i] : (double)x[i];
		}
		else
		{
			unsigned long long n;
			if (!(p = at(l, offset, 1)))
				return bad(l);
			offset++;
			if (*p == 'i')
			{
				x = integers(l, &offset, count, 4);
				for (i = 0; x && i < count; i++)
					v->num[i] = (double)x[i];
			}
			else if (*p == 't')
			{
				const unsigned char *table;
				if (!(p = at(l, offset, 4)))
					return bad(l);
				n = u32(p);
				table = at(l, offset + 4, n * (unsigned)size);
				if (!table)
					return bad(l);
				offset += 4 + n * (unsigned)size;
				x = integers(l, &offset, count, 4);
				for (i = 0; x && i < count; i++)
				{
					if (x[i] < 0 || (unsigned long long)x[i] >= n)
						return bad(l);
					v->num[i] = number(table + (size_t)x[i] * (unsigned)size, base);
				}
			}
			else
				return bad(l);
		}
	}
	else
	{
		if (count > l->size || !(p = at(l, offset, count * (unsigned)(comps * size))))
			return bad(l);
		v->num = usd_alloc(l->arena, (size_t)count, sizeof(double) * (unsigned)comps);
		if (!v->num)
			return 0;
		for (i = 0; i < count * (unsigned)comps; i++)
			v->num[i] = number(p + i * (unsigned)size, base);
	}
	if (l->arena->err != MESH_OK)
		return 0;
	v->count = (size_t)count;
	v->kind = USD_NUMBERS;
	if (type >= T_QUATD && type <= T_QUATH)
		real_first(v);
	return 1;
}

/* A dictionary is only read to be gone over. */
static int skip_dictionary(UsdLayer *l, unsigned long long *offset)
{
	const unsigned char *p = at(l, *offset, 8);
	unsigned long long n, i;
	if (!p || (n = u64(p)) > l->size)
		return bad(l);
	*offset += 8;
	for (i = 0; i < n; i++)
	{
		unsigned long long jump;
		if (!(p = at(l, *offset, 12)))
			return bad(l);
		jump = u64(p + 4);
		if (jump < 8 || jump > l->size)
			return bad(l);
		*offset += 4 + jump + 8;
	}
	return 1;
}

/* A list of count items: 'p'aths, 't'okens, 's'trings, 'r'eferences, or
 * pa'y'loads. */
static int read_items(UsdLayer *l, UsdValue *v, char what, unsigned long long *offset, UsdListOp op)
{
	const unsigned char *p = at(l, *offset, 8);
	unsigned long long n, i;
	UsdItem *it;
	const unsigned int size = what == 'r' ? 24 : what == 'y' ? (l->version >= 0x800 ? 24 : 8) : 4;

	if (!p || (n = u64(p)) > l->size / 4)
		return bad(l);
	*offset += 8;
	it = usd_alloc(l->arena, v->count + (size_t)n, sizeof(UsdItem));
	if (!it)
		return 0;
	if (v->count)
		memcpy(it, v->item, v->count * sizeof(UsdItem));
	for (i = 0; i < n; i++)
	{
		UsdItem *t = &it[v->count + i];
		if (!(p = at(l, *offset, size)))
			return bad(l);
		*offset += size;
		t->op = op;
		if (what == 'p')
			t->s = path_text(l, u32(p));
		else if (what == 't')
			t->s = token(l, u32(p));
		else if (what == 's')
			t->s = string(l, u32(p));
		else
		{
			t->s = string(l, u32(p));
			t->path = path_text(l, u32(p + 4));
			if (what == 'r' && !skip_dictionary(l, offset))
				return 0;
		}
	}
	v->item = it;
	v->count += (size_t)n;
	v->kind = USD_ITEMS;
	return l->arena->err == MESH_OK;
}

static int read_value(UsdLayer *l, unsigned long long rep, UsdValue *v, int depth)
{
	const int array = (int)(rep >> 63), inlined = rep >> 62 & 1, compressed = rep >> 61 & 1, type = rep >> 48 & 255;
	unsigned long long payload = rep & 0xffffffffffffULL, n, i;
	const unsigned char *p;
	char base;

	memset(v, 0, sizeof(*v));
	if (number_type(type, &base))
		return read_numbers(l, v, type, payload, array, inlined, compressed);
	switch (type)
	{
	case T_STRING:
	case T_TOKEN:
	case T_ASSET:
		v->is_array = array;
		v->comps = 1;
		if (inlined)
		{
			v->item = usd_alloc(l->arena, 1, sizeof(UsdItem));
			if (!v->item)
				return 0;
			v->item->s = type == T_STRING ? string(l, payload) : token(l, payload);
			v->count = 1;
			v->kind = USD_ITEMS;
			return 1;
		}
		if (!array)
			return bad(l);
		v->kind = USD_ITEMS;
		if (!payload)
			return 1;
		if (l->version < 0x500)
			payload += 4;
		if (l->version < 0x700)
		{
			if (!(p = at(l, payload, 4)))
				return bad(l);
			n = u32(p);
			payload += 4;
		}
		else
		{
			if (!(p = at(l, payload, 8)))
				return bad(l);
			n = u64(p);
			payload += 8;
		}
		if (n > l->size || !(p = at(l, payload, n * 4)))
			return bad(l);
		v->item = usd_alloc(l->arena, (size_t)n, sizeof(UsdItem));
		if (!v->item)
			return 0;
		for (i = 0; i < n; i++)
			v->item[i].s = type == T_STRING ? string(l, u32(p + i * 4)) : token(l, u32(p + i * 4));
		v->count = (size_t)n;
		return 1;
	case T_SPECIFIER:
		v->num = usd_alloc(l->arena, 1, sizeof(double));
		if (!v->num)
			return 0;
		v->num[0] = (double)payload;
		v->count = 1;
		v->comps = 1;
		v->kind = USD_NUMBERS;
		return 1;
	case T_BLOCK:
		v->kind = USD_BLOCK;
		return 1;
	case T_TOKEN_OP:
	case T_STRING_OP:
	case T_PATH_OP:
	case T_REFERENCE_OP:
	case T_PAYLOAD_OP:
	{
		static const UsdListOp ops[5] = {USD_EXPLICIT, USD_APPEND, USD_PREPEND, USD_APPEND, USD_DELETE};
		static const int bits[5] = {2, 4, 32, 64, 8};
		const char what = type == T_TOKEN_OP ? 't' : type == T_STRING_OP ? 's' : type == T_PATH_OP ? 'p' : type == T_REFERENCE_OP ? 'r' : 'y';
		int k;
		if (!(p = at(l, payload, 1)))
			return bad(l);
		payload++;
		v->kind = USD_ITEMS;
		for (k = 0; k < 5; k++)
			if (p[0] & bits[k] && !read_items(l, v, what, &payload, ops[k]))
				return 0;
		return 1;
	}
	case T_PATHS:
		return read_items(l, v, 'p', &payload, USD_EXPLICIT);
	case T_TOKENS:
		return read_items(l, v, 't', &payload, USD_EXPLICIT);
	case T_STRINGS:
		return read_items(l, v, 's', &payload, USD_EXPLICIT);
	case T_PAYLOAD:
		if (!(p = at(l, payload, 8)))
			return bad(l);
		v->item = usd_alloc(l->arena, 1, sizeof(UsdItem));
		if (!v->item)
			return 0;
		v->item->s = string(l, u32(p));
		v->item->path = path_text(l, u32(p + 4));
		v->count = 1;
		v->kind = USD_ITEMS;
		return 1;
	case T_SELECTION:
		if (!(p = at(l, payload, 8)) || (n = u64(p)) > l->size || !(p = at(l, payload + 8, n * 8)))
			return bad(l);
		v->item = usd_alloc(l->arena, (size_t)n, sizeof(UsdItem));
		if (!v->item)
			return 0;
		for (i = 0; i < n; i++)
		{
			v->item[i].s = string(l, u32(p + i * 8));
			v->item[i].path = string(l, u32(p + i * 8 + 4));
		}
		v->count = (size_t)n;
		v->kind = USD_ITEMS;
		return 1;
	case T_SAMPLES:
		/* the times, then the values: each is preceded by the way over what it holds */
		if (depth)
			return bad(l);
		if (!(p = at(l, payload, 8)))
			return bad(l);
		payload += u64(p) + 8;
		if (!(p = at(l, payload, 8)))
			return bad(l);
		payload += u64(p);
		if (!(p = at(l, payload, 8)))
			return bad(l);
		if (!u64(p))
			return 1;
		if (!(p = at(l, payload + 8, 8)))
			return bad(l);
		return read_value(l, u64(p), v, depth + 1);
	default:
		return 1;
	}
}

static int open_crate(UsdLayer *l)
{
	static const char *const names[6] = {"TOKENS", "STRINGS", "FIELDS", "FIELDSETS", "PATHS", "SPECS"};
	unsigned long long start[6] = {0}, size[6] = {0}, n, i, k, o, nfield, nset, nspec;
	long long *a, *b, *c;
	const unsigned char *p;
	unsigned char *text;
	UsdArena *mem = l->arena;
	UsdField *field;
	long long *set;
	struct { size_t at; UsdNode *parent; } *todo;
	size_t left = 0;
	long got;

	if (l->size < 88)
		return bad(l);
	l->version = l->data[8] << 16 | l->data[9] << 8 | l->data[10];
	if (l->version < 0x400 || l->version >= 0x10000)
	{
		mem->err = MESH_ERR_VARIANT;
		return 0;
	}
	o = u64(l->data + 16);
	if (!(p = at(l, o, 8)) || (n = u64(p)) > 64 || !(p = at(l, o + 8, n * 32)))
		return bad(l);
	for (i = 0; i < n; i++, p += 32)
		for (k = 0; k < 6; k++)
			if (strncmp((const char *)p, names[k], 16) == 0)
			{
				start[k] = u64(p + 16);
				size[k] = u64(p + 24);
			}
	for (k = 0; k < 6; k++)
		if (!start[k] || !at(l, start[k], size[k]) || size[k] < 8)
			return bad(l);

	/* the tokens, one after the other with a zero after each */
	if (!(p = at(l, start[0], 24)))
		return bad(l);
	n = u64(p);
	o = u64(p + 8);
	k = u64(p + 16);
	if (!(p = at(l, start[0] + 24, k)) || o > k * 256 || n > o)
		return bad(l);
	text = usd_alloc(mem, (size_t)o + 1, 1);
	l->token = usd_alloc(mem, (size_t)n, sizeof(char *));
	if (!text || !l->token)
		return 0;
	got = n ? unpack(p, (size_t)k, text, (size_t)o) : 0;
	if (got < 0)
		return bad(l);
	for (i = 0, k = 0; i < n; i++)
	{
		if (k >= (unsigned long long)got)
			return bad(l);
		l->token[i] = (const char *)text + k;
		k += strlen((const char *)text + k) + 1;
	}
	l->ntoken = (size_t)n;

	n = u64(l->data + start[1]);
	if (n > l->size || !(l->string = at(l, start[1] + 8, n * 4)))
		return bad(l);
	l->nstring = (size_t)n;

	/* the fields: a name, and where the value is */
	o = start[2];
	nfield = u64(l->data + o);
	o += 8;
	if (!(a = integers(l, &o, nfield, 4)) && mem->err != MESH_OK)
		return 0;
	if (!(p = at(l, o, 8)) || (k = u64(p)) > l->size || !(p = at(l, o + 8, k)))
		return bad(l);
	text = usd_alloc(mem, (size_t)nfield, 8);
	field = usd_alloc(mem, (size_t)nfield, sizeof(UsdField));
	if (!text || !field)
		return 0;
	if (nfield && unpack(p, (size_t)k, text, (size_t)nfield * 8) != (long)(nfield * 8))
		return bad(l);
	for (i = 0; i < nfield; i++)
	{
		field[i].name = token(l, (unsigned long long)a[i]);
		field[i].rep = u64(text + i * 8);
	}

	/* the sets of them, each ended by -1 */
	o = start[3];
	nset = u64(l->data + o);
	o += 8;
	if (!(set = integers(l, &o, nset, 4)) && mem->err != MESH_OK)
		return 0;

	/* the paths, as a tree gone over in depth */
	o = start[4];
	n = u64(l->data + o);
	o += 8;
	if (!(p = at(l, o, 8)))
		return bad(l);
	k = u64(p);
	o += 8;
	if (n > l->size * 256 || k > n)
		return bad(l);
	l->path = usd_alloc(mem, (size_t)n, sizeof(UsdNode *));
	if (!l->path)
		return 0;
	l->npath = (size_t)n;
	a = integers(l, &o, k, 4);
	b = integers(l, &o, k, 4);
	c = integers(l, &o, k, 4);
	todo = usd_alloc(mem, (size_t)k + 1, sizeof(*todo));
	if (!a || !b || !c || !todo)
		return mem->err == MESH_OK ? bad(l) : 0;
	if (k)
		left = 1;
	n = 0;
	while (left)
	{
		size_t q = todo[--left].at;
		UsdNode *parent = todo[left].parent;
		for (;;)
		{
			UsdNode *node;
			/* each is seen once, or the file goes round in circles */
			if (q >= k || n++ >= k || a[q] < 0 || (unsigned long long)a[q] >= l->npath || l->path[a[q]])
				return bad(l);
			node = usd_alloc(mem, 1, sizeof(UsdNode));
			if (!node)
				return 0;
			l->path[a[q]] = node;
			if (!parent)
			{
				node->name = "";
				l->root = node;
			}
			else
			{
				node->name = token(l, (unsigned long long)(b[q] < 0 ? -b[q] : b[q]));
				node->kind = b[q] < 0 ? USD_PROPERTY : node->name[0] == '{' ? USD_VARIANT : USD_PRIM;
				adopt(parent, node);
			}
			if (c[q] > 0 || c[q] == -1)
			{
				if (c[q] > 0)
				{
					if (left > k)
						return bad(l);
					todo[left].at = q + (size_t)c[q];
					todo[left++].parent = parent;
				}
				parent = node;
			}
			else if (c[q] < 0)
				break;
			if (!parent)
				return bad(l);
			q++;
		}
	}
	if (!l->root)
		return bad(l);

	/* the specs give their fields to the paths */
	o = start[5];
	nspec = u64(l->data + o);
	o += 8;
	if (!nspec)
		return bad(l);
	a = integers(l, &o, nspec, 4);
	b = integers(l, &o, nspec, 4);
	if (!a || !b)
		return 0;
	for (i = 0; i < nspec; i++)
	{
		UsdNode *node = a[i] >= 0 && (unsigned long long)a[i] < l->npath ? l->path[a[i]] : NULL;
		if (!node || b[i] < 0 || (unsigned long long)b[i] > nset)
			return bad(l);
		for (k = (unsigned long long)b[i]; k < nset && set[k] != -1; k++)
			;
		node->has_spec = 1;
		node->nfield = (size_t)k - (size_t)b[i];
		node->field = usd_alloc(mem, node->nfield, sizeof(UsdField));
		if (!node->field)
			return 0;
		for (k = 0; k < node->nfield; k++)
		{
			const long long f = set[(size_t)b[i] + k];
			if (f < 0 || (unsigned long long)f >= nfield)
				return bad(l);
			node->field[k] = field[f];
		}
	}
	return 1;
}

/* ------------------------------------------------------------------------- */
/* Text files                                                                */
/* ------------------------------------------------------------------------- */

typedef struct
{
	UsdLayer *l;
	const char *p, *end;
	int depth;
} Text;

#define MAX_DEPTH 200

static int is_name(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == ':' || (unsigned char)c >= 128; }

static void blanks(Text *t)
{
	while (t->p < t->end)
	{
		if (*t->p == ' ' || *t->p == '\t' || *t->p == '\r' || *t->p == '\n' || *t->p == ';' || *t->p == ',')
			t->p++;
		else if (*t->p == '#')
			while (t->p < t->end && *t->p != '\n')
				t->p++;
		else
			break;
	}
}

static int next(Text *t)
{
	blanks(t);
	return t->p < t->end ? (unsigned char)*t->p : 0;
}

static int take(Text *t, char c)
{
	if (next(t) != c || !c)
		return 0;
	t->p++;
	return 1;
}

static int word(Text *t, const char **s, size_t *n)
{
	next(t);
	*s = t->p;
	while (t->p < t->end && is_name(*t->p))
		t->p++;
	*n = (size_t)(t->p - *s);
	return *n > 0;
}

static int same(const char *s, size_t n, const char *w) { return strlen(w) == n && memcmp(s, w, n) == 0; }

/* A string, or a file name between @; NULL when it does not end. */
static const char *quoted(Text *t)
{
	const char c = *t->p;
	const int three = t->end - t->p >= 3 && t->p[1] == c && t->p[2] == c;
	const char *s = t->p + (three ? 3 : 1), *e = s;
	char *r;
	size_t n = 0;
	for (;; e++)
	{
		if (e >= t->end)
			return NULL;
		if (c != '@' && *e == '\\' && t->end - e > 1)
			e++;
		else if (*e == c && (!three || (t->end - e >= 3 && e[1] == c && e[2] == c)))
			break;
	}
	r = usd_alloc(t->l->arena, (size_t)(e - s) + 1, 1);
	if (!r)
		return NULL;
	for (; s < e; s++)
	{
		if (c != '@' && *s == '\\' && e - s > 1)
		{
			s++;
			r[n++] = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
		}
		else
			r[n++] = *s;
	}
	t->p = e + (three ? 3 : 1);
	return r;
}

static const char *bracketed(Text *t)
{
	const char *s = ++t->p, *r;
	while (t->p < t->end && *t->p != '>')
		t->p++;
	if (t->p >= t->end)
		return NULL;
	r = copy_text(t->l->arena, s, (size_t)(t->p - s));
	t->p++;
	return r;
}

/* Goes over a value, without keeping it. */
static int skip_value(Text *t)
{
	int depth = 0;
	do
	{
		const int c = next(t);
		if (!c)
			return bad(t->l);
		if (c == '(' || c == '[' || c == '{')
		{
			depth++;
			t->p++;
		}
		else if (c == ')' || c == ']' || c == '}')
		{
			if (!depth)
				return bad(t->l);
			depth--;
			t->p++;
		}
		else if (c == '"' || c == '\'' || c == '@')
		{
			const UsdMark mark = usd_mark(t->l->arena);
			if (!quoted(t))
				return bad(t->l);
			usd_release(t->l->arena, mark);
		}
		else if (c == '<')
		{
			while (t->p < t->end && *t->p != '>')
				t->p++;
			t->p++;
		}
		else
		{
			const char *s = t->p;
			while (t->p < t->end && (is_name(*t->p) || *t->p == '.' || *t->p == '-' || *t->p == '+' || *t->p == '='))
				t->p++;
			if (t->p == s)
				t->p++;
		}
	} while (depth);
	return 1;
}

typedef struct
{
	double *num;
	size_t nnum, cnum;
	UsdItem *item;
	size_t nitem, citem;
} Gather;

static int more(UsdArena *a, void **p, size_t *cap, size_t n, size_t item)
{
	void *q;
	if (n < *cap)
		return 1;
	q = usd_alloc(a, *cap ? *cap * 2 : 16, item);
	if (!q)
		return 0;
	if (n)
		memcpy(q, *p, n * item);
	*p = q;
	*cap = *cap ? *cap * 2 : 16;
	return 1;
}

/* One item: a number, a tuple of them, a text, a path or a file. */
static int gather(Text *t, Gather *g)
{
	const int c = next(t);
	const char *s;
	size_t n;
	if (c == '(')
	{
		t->p++;
		if (++t->depth > MAX_DEPTH)
			return bad(t->l);
		while (next(t) && *t->p != ')')
			if (!gather(t, g))
				return 0;
		t->depth--;
		return take(t, ')') ? 1 : bad(t->l);
	}
	if (c == '"' || c == '\'' || c == '@' || c == '<')
	{
		UsdItem *it;
		if (!more(t->l->arena, (void **)&g->item, &g->citem, g->nitem, sizeof(UsdItem)))
			return 0;
		it = &g->item[g->nitem++];
		memset(it, 0, sizeof(*it));
		it->s = c == '<' ? bracketed(t) : quoted(t);
		if (!it->s)
			return bad(t->l);
		if (c == '@' && next(t) == '<' && !(it->path = bracketed(t)))
			return bad(t->l);
		return 1;
	}
	if (!more(t->l->arena, (void **)&g->num, &g->cnum, g->nnum, sizeof(double)))
		return 0;
	if (mesh_number(&t->p, t->end, &g->num[g->nnum]))
	{
		g->nnum++;
		return 1;
	}
	if (c == '-' || c == '+')
		t->p++;
	if (!word(t, &s, &n))
		return bad(t->l);
	g->num[g->nnum++] = same(s, n, "true") ? 1 : same(s, n, "inf") ? (c == '-' ? -INFINITY : INFINITY) : same(s, n, "nan") ? NAN : 0;
	return 1;
}

static int parse_value(Text *t, UsdValue *v)
{
	Gather g;
	size_t items = 0;
	memset(v, 0, sizeof(*v));
	memset(&g, 0, sizeof(g));
	if (next(t) == 'N' && t->end - t->p >= 4 && memcmp(t->p, "None", 4) == 0)
	{
		t->p += 4;
		v->kind = USD_BLOCK;
		return 1;
	}
	if (next(t) == '{')
		return skip_value(t);
	if (take(t, '['))
	{
		v->is_array = 1;
		while (next(t) && *t->p != ']')
		{
			const size_t before = g.nitem;
			if (!gather(t, &g))
				return 0;
			/* what follows a reference: its offset in time */
			if (g.nitem > before && next(t) == '(' && !skip_value(t))
				return 0;
			items++;
		}
		if (!take(t, ']'))
			return bad(t->l);
	}
	else
	{
		if (!gather(t, &g))
			return 0;
		items = 1;
	}
	if (g.nitem)
	{
		v->kind = USD_ITEMS;
		v->item = g.item;
		v->count = g.nitem;
		v->comps = 1;
	}
	else
	{
		v->kind = USD_NUMBERS;
		v->num = g.num;
		v->count = items;
		v->comps = items ? (int)(g.nnum / items) : 0;
		if (items && (g.nnum % items || g.nnum / items > 16))
			return bad(t->l);
	}
	return 1;
}

static UsdValue *add_field(Text *t, UsdNode *n, const char *name, size_t len)
{
	size_t cap = n->nfield;
	UsdField *f;
	/* (there are few: they are copied each time their number is a power of two) */
	if (!(cap & (cap - 1)))
	{
		f = usd_alloc(t->l->arena, cap ? cap * 2 : 2, sizeof(UsdField));
		if (!f)
			return NULL;
		if (cap)
			memcpy(f, n->field, cap * sizeof(UsdField));
		n->field = f;
	}
	f = &n->field[n->nfield];
	f->name = copy_text(t->l->arena, name, len);
	f->value = usd_alloc(t->l->arena, 1, sizeof(UsdValue));
	if (!f->name || !f->value)
		return NULL;
	n->nfield++;
	return f->value;
}

/* The value of a list, added to what other lines already said of it. */
static int list_value(Text *t, UsdNode *n, const char *name, size_t len, UsdListOp op)
{
	UsdValue v, *w = NULL;
	UsdItem *it;
	size_t i;
	if (!parse_value(t, &v))
		return 0;
	for (i = 0; i < n->nfield; i++)
		if (same(name, len, n->field[i].name))
			w = n->field[i].value;
	if (!w && !(w = add_field(t, n, name, len)))
		return 0;
	if (v.kind != USD_ITEMS)
		v.count = 0;
	it = usd_alloc(t->l->arena, w->count + v.count, sizeof(UsdItem));
	if (!it)
		return 0;
	if (w->count)
		memcpy(it, w->item, w->count * sizeof(UsdItem));
	for (i = 0; i < v.count; i++)
	{
		it[w->count + i] = v.item[i];
		it[w->count + i].op = op;
	}
	w->item = it;
	w->count += v.count;
	w->comps = 1;
	w->kind = USD_ITEMS;
	return 1;
}

static int list_op(const char *s, size_t n, UsdListOp *op)
{
	*op = same(s, n, "delete") || same(s, n, "reorder") ? USD_DELETE : same(s, n, "append") || same(s, n, "add") ? USD_APPEND : USD_PREPEND;
	return *op != USD_PREPEND || same(s, n, "prepend");
}

/* Between parentheses: what is said of a layer, a prim or a property. */
static int parse_metadata(Text *t, UsdNode *n)
{
	const char *s;
	size_t len;
	UsdListOp op = USD_EXPLICIT;
	if (!take(t, '('))
		return 1;
	while (next(t) && *t->p != ')')
	{
		if (*t->p == '"' || *t->p == '\'')
		{
			if (!quoted(t))
				return bad(t->l);
			continue;
		}
		if (!word(t, &s, &len))
			return bad(t->l);
		if (next(t) != '=')
		{
			if (!list_op(s, len, &op))
				return bad(t->l);
			if (!word(t, &s, &len))
				return bad(t->l);
		}
		if (!take(t, '='))
			return bad(t->l);
		if (same(s, len, "references") || same(s, len, "payload") || same(s, len, "inherits") || same(s, len, "specializes"))
		{
			const int inherits = same(s, len, "inherits");
			if (!list_value(t, n, inherits ? "inheritPaths" : s, inherits ? 12 : len, op))
				return 0;
			/* the offset in time of a reference */
			if (next(t) == '(' && !skip_value(t))
				return 0;
		}
		else if (same(s, len, "variants") && next(t) == '{')
		{
			/* string set = "selection" */
			UsdValue *v = add_field(t, n, "variantSelection", 16);
			size_t cap = 0;
			if (!v)
				return 0;
			v->kind = USD_ITEMS;
			t->p++;
			while (next(t) && *t->p != '}')
			{
				const char *k;
				if (!word(t, &k, &len) || !word(t, &k, &len) || !take(t, '=') || (next(t) != '"' && *t->p != '\''))
					return bad(t->l);
				if (!more(t->l->arena, (void **)&v->item, &cap, v->count, sizeof(UsdItem)))
					return 0;
				memset(&v->item[v->count], 0, sizeof(UsdItem));
				v->item[v->count].s = copy_text(t->l->arena, k, len);
				v->item[v->count].path = quoted(t);
				if (!v->item[v->count].s || !v->item[v->count].path)
					return bad(t->l);
				v->count++;
			}
			if (!take(t, '}'))
				return bad(t->l);
		}
		else if (same(s, len, "subLayers") || same(s, len, "defaultPrim") || same(s, len, "upAxis") || same(s, len, "interpolation") || same(s, len, "active"))
		{
			UsdValue *v = add_field(t, n, s, len);
			if (!v || !parse_value(t, v))
				return 0;
		}
		else if (!skip_value(t))
			return 0;
		op = USD_EXPLICIT;
	}
	return take(t, ')') ? 1 : bad(t->l);
}

static UsdNode *add_node(Text *t, UsdNode *parent, UsdNodeKind kind, const char *name, size_t len)
{
	UsdNode *c;
	/* (a property may come in several lines: its value, its samples, its source) */
	if (kind == USD_PROPERTY)
		for (c = parent->child; c; c = c->next)
			if (c->kind == kind && same(name, len, c->name))
				return c;
	c = usd_alloc(t->l->arena, 1, sizeof(UsdNode));
	if (!c)
		return NULL;
	c->name = copy_text(t->l->arena, name, len);
	if (!c->name)
		return NULL;
	c->kind = kind;
	c->has_spec = 1;
	adopt(parent, c);
	return c;
}

static int parse_body(Text *t, UsdNode *n, int root);

static int parse_prim(Text *t, UsdNode *parent, int specifier)
{
	const char *s, *name;
	size_t len;
	UsdNode *n;
	UsdValue *v, type;
	memset(&type, 0, sizeof(type));
	if (next(t) != '"' && *t->p != '\'')
	{
		if (!word(t, &s, &len))
			return bad(t->l);
		type.item = usd_alloc(t->l->arena, 1, sizeof(UsdItem));
		if (!type.item || !(type.item->s = copy_text(t->l->arena, s, len)))
			return 0;
		type.count = 1;
		type.comps = 1;
		type.kind = USD_ITEMS;
	}
	if ((next(t) != '"' && *t->p != '\'') || !(name = quoted(t)))
		return bad(t->l);
	n = add_node(t, parent, USD_PRIM, name, strlen(name));
	if (!n || !(v = add_field(t, n, "specifier", 9)))
		return 0;
	v->num = usd_alloc(t->l->arena, 1, sizeof(double));
	if (!v->num)
		return 0;
	v->num[0] = specifier;
	v->count = 1;
	v->comps = 1;
	v->kind = USD_NUMBERS;
	if (type.count)
	{
		if (!(v = add_field(t, n, "typeName", 8)))
			return 0;
		*v = type;
	}
	if (!parse_metadata(t, n))
		return 0;
	if (!take(t, '{'))
		return bad(t->l);
	return parse_body(t, n, 0);
}

static int parse_variants(Text *t, UsdNode *n)
{
	const char *set, *sel;
	if ((next(t) != '"' && *t->p != '\'') || !(set = quoted(t)) || !take(t, '=') || !take(t, '{'))
		return bad(t->l);
	while (next(t) == '"' || next(t) == '\'')
	{
		UsdNode *v;
		char *name;
		size_t a = strlen(set), b;
		if (!(sel = quoted(t)))
			return bad(t->l);
		b = strlen(sel);
		name = usd_alloc(t->l->arena, a + b + 4, 1);
		if (!name)
			return 0;
		name[0] = '{';
		memcpy(name + 1, set, a);
		name[a + 1] = '=';
		memcpy(name + a + 2, sel, b);
		name[a + b + 2] = '}';
		v = add_node(t, n, USD_VARIANT, name, a + b + 3);
		if (!v || !parse_metadata(t, v))
			return 0;
		if (!take(t, '{'))
			return bad(t->l);
		if (!parse_body(t, v, 0))
			return 0;
	}
	return take(t, '}') ? 1 : bad(t->l);
}

static int parse_samples(Text *t, UsdNode *n)
{
	int first = 1;
	double time;
	if (!take(t, '{'))
		return bad(t->l);
	while (next(t) && *t->p != '}')
	{
		if (!mesh_number(&t->p, t->end, &time) || !take(t, ':'))
			return bad(t->l);
		if (first)
		{
			UsdValue *v = add_field(t, n, "timeSamples", 11);
			if (!v || !parse_value(t, v))
				return 0;
		}
		else if (!skip_value(t))
			return 0;
		first = 0;
	}
	return take(t, '}') ? 1 : bad(t->l);
}

/* A property: its type and name, then a value, samples or connections. */
static int parse_property(Text *t, UsdNode *n, const char *s, size_t len)
{
	UsdListOp op = USD_EXPLICIT, o;
	UsdNode *p;
	const char *suffix = NULL;
	size_t nsuffix = 0;
	int rel;
	if (list_op(s, len, &o))
	{
		op = o;
		if (!word(t, &s, &len))
			return bad(t->l);
	}
	while (same(s, len, "custom") || same(s, len, "uniform") || same(s, len, "varying") || same(s, len, "config"))
		if (!word(t, &s, &len))
			return bad(t->l);
	rel = same(s, len, "rel");
	if (take(t, '[') && !take(t, ']'))
		return bad(t->l);
	if (!word(t, &s, &len))
		return bad(t->l);
	if (t->p < t->end && *t->p == '.')
	{
		t->p++;
		if (!word(t, &suffix, &nsuffix))
			return bad(t->l);
	}
	p = add_node(t, n, USD_PROPERTY, s, len);
	if (!p)
		return 0;
	if (take(t, '='))
	{
		if (rel || (suffix && same(suffix, nsuffix, "connect")))
		{
			if (!list_value(t, p, rel ? "targetPaths" : "connectionPaths", rel ? 11 : 15, op))
				return 0;
		}
		else if (suffix && same(suffix, nsuffix, "timeSamples"))
		{
			if (!parse_samples(t, p))
				return 0;
		}
		else if (suffix)
		{
			if (!skip_value(t))
				return 0;
		}
		else
		{
			UsdValue *v = add_field(t, p, "default", 7);
			if (!v || !parse_value(t, v))
				return 0;
		}
	}
	return parse_metadata(t, p);
}

static int parse_body(Text *t, UsdNode *n, int root)
{
	const char *s;
	size_t len;
	if (++t->depth > MAX_DEPTH)
		return bad(t->l);
	while (next(t) && *t->p != '}')
	{
		int ok;
		if (!word(t, &s, &len))
			return bad(t->l);
		if (same(s, len, "def") || same(s, len, "over") || same(s, len, "class"))
			ok = parse_prim(t, n, *s == 'd' ? 0 : *s == 'o' ? 1 : 2);
		else if (same(s, len, "variantSet"))
			ok = parse_variants(t, n);
		else if (same(s, len, "reorder"))
			ok = word(t, &s, &len) && take(t, '=') ? skip_value(t) : bad(t->l);
		else
			ok = root ? bad(t->l) : parse_property(t, n, s, len);
		if (!ok || t->l->arena->err != MESH_OK)
			return bad(t->l);
	}
	t->depth--;
	return root ? (next(t) ? bad(t->l) : 1) : take(t, '}') ? 1 : bad(t->l);
}

static int open_text(UsdLayer *l)
{
	Text t;
	t.l = l;
	t.p = (const char *)l->data;
	t.end = t.p + l->size;
	t.depth = 0;
	l->root = usd_alloc(l->arena, 1, sizeof(UsdNode));
	if (!l->root)
		return 0;
	l->root->name = "";
	l->root->has_spec = 1;
	return parse_metadata(&t, l->root) && parse_body(&t, l->root, 1);
}

/* ------------------------------------------------------------------------- */

int usd_open_layer(UsdLayer *l)
{
	const size_t bom = l->size >= 3 && memcmp(l->data, "\xef\xbb\xbf", 3) == 0 ? 3 : 0;
	if (l->size >= 8 && memcmp(l->data, "PXR-USDC", 8) == 0)
		open_crate(l);
	else if (l->size >= bom + 5 && memcmp(l->data + bom, "#usda", 5) == 0)
	{
		if (bom)
			memset(l->data, ' ', bom);
		open_text(l);
	}
	else
		bad(l);
	return l->arena->err;
}

UsdValue usd_field(UsdLayer *l, const UsdNode *n, const char *name)
{
	const UsdField *f = find_field(n, name);
	UsdValue v;
	memset(&v, 0, sizeof(v));
	if (!f)
		return v;
	if (f->value)
		return *f->value;
	if (!read_value(l, f->rep, &v, 0))
		memset(&v, 0, sizeof(v));
	return v;
}
