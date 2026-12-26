/*
 *  LAS and LAZ: clouds of points measured by laser - see mesh3d.h.
 *  C library only.
 *
 *  SPDX-License-Identifier: Apache-2.0
 *
 *  The decompression of LAZ is written after LASzip by Martin Isenburg
 *  (rapidlasso GmbH) and its rewriting laz-perf by Howard Butler, Uday Verma
 *  and Andrew Bell (Hobu, Inc.), both under the Apache License 2.0. The entropy
 *  coder is FastAC by Amir Said, under the BSD licence of 2 clauses. Both are in
 *  LICENCE. What changed: C instead of C++, only what is needed to place and
 *  colour the points is decoded, and damaged data cannot lead out of the tables.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

/* Above this, one point out of n is drawn: the picture has fewer dots. */
#define MAX_POINTS 3000000

typedef unsigned int u32;
typedef unsigned char u8;

static u32 rd16(const u8 *p) { return p[0] | (u32)p[1] << 8; }
static u32 rd32(const u8 *p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
static unsigned long long rd64(const u8 *p) { return rd32(p) | (unsigned long long)rd32(p + 4) << 32; }
static double rdf64(const u8 *p)
{
	unsigned long long v = rd64(p);
	double d;
	memcpy(&d, &v, 8);
	return d;
}

/* ------------------------------------------------------------------------- */
/* The entropy coder                                                         */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const u8 *p, *end;   /* zeros are read past the end */
	u32 value, length;
	int on;              /* there is data: a layer may be empty */
	u32 over;            /* zeros read: a few are needed, more is a file cut short */
} Coder;

typedef struct
{
	u32 *dist, *count, *table;
	u32 n, total, cycle, left, shift, size;
	u32 born;            /* the chunk the model was reset for */
} Model;

typedef struct
{
	u32 prob, zeros, total, cycle, left;
} BitModel;

typedef struct
{
	Model bits[22];      /* one for each context */
	Model corr[32];
	BitModel corr0;
	u32 width, k, born;
} IntModel;

typedef struct
{
	u32 chunk;           /* models born for another one are reset first */
	int failed;
} State;

static u32 next_byte(Coder *c)
{
	if (c->p < c->end)
		return *c->p++;
	c->over++;
	return 0;
}

static void coder_start(Coder *c, const u8 *p, const u8 *end)
{
	int i;
	c->p = p;
	c->end = end;
	c->length = 0xFFFFFFFFu;
	c->value = c->over = 0;
	for (i = 0; i < 4; i++)
		c->value = c->value << 8 | next_byte(c);
	c->on = 1;
}

static void renorm(Coder *c)
{
	int i;
	for (i = 0; i < 4 && c->length < 0x01000000u; i++)
	{
		c->value = c->value << 8 | next_byte(c);
		c->length <<= 8;
	}
	if (!c->length)
		c->length = 0xFFFFFFFFu;
}

static void model_update(Model *m)
{
	u32 k, sum = 0, s = 0, scale;
	if ((m->total += m->cycle) > 32768)
	{
		m->total = 0;
		for (k = 0; k < m->n; k++)
			m->total += (m->count[k] = (m->count[k] + 1) >> 1);
	}
	scale = 0x80000000u / m->total;
	for (k = 0; k < m->n; k++)
	{
		m->dist[k] = (scale * sum) >> 16;
		sum += m->count[k];
		if (m->size)
		{
			u32 w = m->dist[k] >> m->shift;
			while (s < w)
				m->table[++s] = k - 1;
		}
	}
	if (m->size)
	{
		m->table[0] = 0;
		while (s <= m->size)
			m->table[++s] = m->n - 1;
	}
	m->cycle = (5 * m->cycle) >> 2;
	if (m->cycle > (m->n + 6) << 3)
		m->cycle = (m->n + 6) << 3;
	m->left = m->cycle;
}

/* The models are allocated when they are first used: most never are. */
static int model_reset(State *st, Model *m, u32 n)
{
	u32 k;
	if (!m->dist)
	{
		u32 bits = 3;
		m->n = n;
		m->size = 0;
		if (n > 16)
		{
			while (n > 1u << (bits + 2))
				bits++;
			m->size = 1u << bits;
			m->shift = 15 - bits;
		}
		m->dist = malloc((n * 2 + m->size + 2) * sizeof(u32));
		if (!m->dist)
		{
			st->failed = 1;
			return 0;
		}
		m->count = m->dist + n;
		m->table = m->count + n;
	}
	m->total = 0;
	m->cycle = n;
	for (k = 0; k < n; k++)
		m->count[k] = 1;
	model_update(m);
	m->cycle = m->left = (n + 6) >> 1;
	m->born = st->chunk;
	return 1;
}

static u32 symbol(State *st, Coder *c, Model *m, u32 count)
{
	u32 sym, n, x, y = c->length, dv;
	if ((!m->dist || m->born != st->chunk) && !model_reset(st, m, count))
		return 0;
	c->length >>= 15;
	dv = c->value / c->length;
	if (m->size)
	{
		u32 t = dv >> m->shift;
		if (t > m->size)
			t = m->size;
		sym = m->table[t];
		n = m->table[t + 1] + 1;
	}
	else
	{
		sym = 0;
		n = m->n;
	}
	while (n > sym + 1)
	{
		u32 k = (sym + n) >> 1;
		if (m->dist[k] > dv)
			n = k;
		else
			sym = k;
	}
	x = m->dist[sym] * c->length;
	if (sym != m->n - 1)
		y = m->dist[sym + 1] * c->length;
	c->value -= x;
	c->length = y - x;
	if (c->length < 0x01000000u)
		renorm(c);
	m->count[sym]++;
	if (--m->left == 0)
		model_update(m);
	return sym;
}

static u32 raw_bits(Coder *c, u32 bits)
{
	u32 sym, low = 0, at = 0;
	if (bits > 19)
	{
		low = raw_bits(c, 16);
		at = 16;
		bits -= 16;
	}
	c->length >>= bits;
	sym = c->value / c->length;
	c->value -= c->length * sym;
	if (c->length < 0x01000000u)
		renorm(c);
	return (sym & ((1u << bits) - 1)) << at | low;
}

static void bit_reset(BitModel *m)
{
	m->zeros = 1;
	m->total = 2;
	m->prob = 1u << 12;
	m->cycle = m->left = 4;
}

static u32 one_bit(Coder *c, BitModel *m)
{
	u32 x = m->prob * (c->length >> 13), sym = c->value >= x;
	if (sym)
	{
		c->value -= x;
		c->length -= x;
	}
	else
	{
		c->length = x;
		m->zeros++;
	}
	if (c->length < 0x01000000u)
		renorm(c);
	if (--m->left == 0)
	{
		if ((m->total += m->cycle) > 8192)
		{
			m->total = (m->total + 1) >> 1;
			m->zeros = (m->zeros + 1) >> 1;
			if (m->zeros == m->total)
				m->total++;
		}
		m->prob = (m->zeros * (0x80000000u / m->total)) >> 18;
		m->cycle = (5 * m->cycle) >> 2;
		if (m->cycle > 64)
			m->cycle = 64;
		m->left = m->cycle;
	}
	return sym;
}

/* A number coded as its difference with a prediction, on 16 or 32 bits. */
static u32 integer(State *st, Coder *c, IntModel *m, u32 width, u32 pred, u32 context)
{
	u32 k, v;
	if (m->born != st->chunk)
	{
		bit_reset(&m->corr0);
		m->born = st->chunk;
		m->width = width;
	}
	k = m->k = symbol(st, c, &m->bits[context], width + 1);
	if (!k)
		v = one_bit(c, &m->corr0);
	else if (k < 32)
	{
		v = symbol(st, c, &m->corr[k - 1], k <= 8 ? 1u << k : 256);
		if (k > 8)
			v = v << (k - 8) | raw_bits(c, k - 8);
		if (v >= 1u << (k - 1))
			v++;
		else
			v -= (1u << k) - 1;
	}
	else
		v = 0x80000000u;
	v += pred;
	return width == 16 ? v & 0xFFFF : v;
}

static void model_free(Model *m, size_t n)
{
	while (n--)
		free(m[n].dist);
}

static void integer_free(IntModel *m)
{
	model_free(m->bits, sizeof(m->bits) / sizeof(*m->bits));
	model_free(m->corr, sizeof(m->corr) / sizeof(*m->corr));
}

/* The middle of the last five values, more or less. */
typedef struct { int v[5], high; } Median;

static void median_add(Median *m, int v)
{
	int *a = m->v, i;
	if (m->high)
	{
		if (v < a[2])
		{
			a[4] = a[3];
			a[3] = a[2];
			for (i = 2; i > 0 && v < a[i - 1]; i--)
				a[i] = a[i - 1];
			a[i] = v;
			return;
		}
		if (v < a[3])
		{
			a[4] = a[3];
			a[3] = v;
		}
		else
			a[4] = v;
		m->high = 0;
	}
	else
	{
		if (a[2] < v)
		{
			a[0] = a[1];
			a[1] = a[2];
			for (i = 2; i < 4 && a[i + 1] < v; i++)
				a[i] = a[i + 1];
			a[i] = v;
			return;
		}
		if (a[1] < v)
		{
			a[0] = a[1];
			a[1] = v;
		}
		else
			a[0] = v;
		m->high = 1;
	}
}

/* ------------------------------------------------------------------------- */
/* The points                                                                */
/* ------------------------------------------------------------------------- */

typedef struct
{
	int x, y, z;
	unsigned short rgb[3];
	u8 cls;
	u8 withheld;
} Point;

typedef struct
{
	Model used, diff[6];
} RgbModel;

/* Formats 0 to 5: the fields of a point follow one another in one stream. */
typedef struct
{
	Model changed, bits[256], cls[256], angle[2], user[256];
	IntModel intensity, source, dx, dy, z;
	Median mx[16], my[16];
	int height[8];
	u32 last_intensity[16];
	u8 last[20];
	int x, y, zz;

	Model time_multi, time_0diff;
	IntModel time;
	unsigned long long times[4];
	int time_diff[4], extreme[4];
	u32 tl, tn;

	RgbModel rgb;
	u32 c[3];

	Model *extra;
	u8 *last_extra;
} Old;

/* Formats 6 to 10: a stream for each field, models for each scanner channel. */
typedef struct
{
	int used;
	Model changed[8], channel, rn_same, nr[16], rn[16], cls[64], flags[64];
	IntModel dx, dy, z;
	Median mx[12], my[12];
	int lz[8];
	int x, y, zz;
	u32 n, r, klass, flag;
	int time_changed;
	int rgb_used;
	RgbModel rgb;
	u32 c[3];
} Channel;

typedef struct
{
	State st;
	int layered;
	int has_time, has_rgb;
	int version;
	size_t extra;          /* bytes after the known fields */
	size_t raw;            /* the first point of a chunk is stored as it is */
	size_t rgb_at;         /* in it */
	Old *old;
	Channel *ch;
	Coder xy, zc, clsc, flagc, rgbc;
	int channel, rgb_channel;
} Laz;

static int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* The colour after the one in from, the two halves of 16 bits apart. */
static void rgb_next(State *st, Coder *c, RgbModel *m, const u32 *from, u32 *out)
{
	u32 sym = symbol(st, c, &m->used, 128), r[3];
	int half;
#define RGB_DIFF(i, pred) (((symbol(st, c, &m->diff[i], 256) + (u32)(pred)) & 255))
	u32 lo[3], hi[3];
	int j;
	for (j = 0; j < 3; j++)
	{
		lo[j] = from[j] & 255;
		hi[j] = from[j] >> 8;
	}
	r[0] = sym & 1 ? RGB_DIFF(0, lo[0]) : lo[0];
	r[0] |= (sym & 2 ? RGB_DIFF(1, hi[0]) : hi[0]) << 8;
	if (sym & 64)
	{
		half = (int)(r[0] & 255) - (int)lo[0];
		r[1] = sym & 4 ? RGB_DIFF(2, clamp8(half + (int)lo[1])) : lo[1];
		if (sym & 16)
		{
			half = (half + (int)r[1] - (int)lo[1]) / 2;
			r[2] = RGB_DIFF(4, clamp8(half + (int)lo[2]));
		}
		else
			r[2] = lo[2];
		half = (int)(r[0] >> 8) - (int)hi[0];
		r[1] |= (sym & 8 ? RGB_DIFF(3, clamp8(half + (int)hi[1])) : hi[1]) << 8;
		if (sym & 32)
		{
			half = (half + (int)(r[1] >> 8) - (int)hi[1]) / 2;
			r[2] |= RGB_DIFF(5, clamp8(half + (int)hi[2])) << 8;
		}
		else
			r[2] |= hi[2] << 8;
	}
	else
		r[1] = r[2] = r[0];
	memcpy(out, r, sizeof(r));
}

/* The time says nothing to a picture, but it is on the way to the colours. */
static void time_next(State *st, Coder *c, Old *o)
{
	int turns;
	for (turns = 0; turns < 8; turns++)
	{
		u32 l = o->tl;
		int d = o->time_diff[l], diff, full = 0;
		u32 multi;
		if (!d)
		{
			multi = symbol(st, c, &o->time_0diff, 6);
			if (multi == 0)
				return;
			if (multi == 1)
			{
				o->time_diff[l] = (int)integer(st, c, &o->time, 32, 0, 0);
				o->times[l] += (unsigned long long)(long long)o->time_diff[l];
				o->extreme[l] = 0;
				return;
			}
			if (multi == 2)
				full = 1;
			else
			{
				o->tl = (l + multi - 2) & 3;
				continue;
			}
		}
		else
		{
			multi = symbol(st, c, &o->time_multi, 516);
			if (multi == 511)
				return;
			if (multi == 512)
				full = 1;
			else if (multi > 512)
			{
				o->tl = (l + multi - 512) & 3;
				continue;
			}
			else
			{
				u32 ctx, pred;
				int far = multi == 0 || multi == 500 || multi == 510;
				if (multi == 0)
					ctx = 7, pred = 0;
				else if (multi < 500)
					ctx = multi == 1 ? 1 : multi < 10 ? 2 : 3, pred = multi * (u32)d;
				else if (multi == 500)
					ctx = 4, pred = 500u * (u32)d;
				else if (multi < 510)
					ctx = 5, pred = (500u - multi) * (u32)d;
				else
					ctx = 6, pred = (u32)-10 * (u32)d;
				diff = (int)integer(st, c, &o->time, 32, pred, ctx);
				o->times[l] += (unsigned long long)(long long)diff;
				if (multi == 1)
					o->extreme[l] = 0;
				else if (far && ++o->extreme[l] > 3)
				{
					o->time_diff[l] = diff;
					o->extreme[l] = 0;
				}
				return;
			}
		}
		if (full)
		{
			unsigned long long high = integer(st, c, &o->time, 32, (u32)(o->times[l] >> 32), 8);
			u32 low = raw_bits(c, 16);
			low |= raw_bits(c, 16) << 16;
			o->tn = (o->tn + 1) & 3;
			o->times[o->tn] = high << 32 | low;
			o->tl = o->tn;
			o->time_diff[o->tl] = 0;
			o->extreme[o->tl] = 0;
			return;
		}
	}
	st->failed = 1;
}

static const u8 return_map[8][8] = {
	{15, 14, 13, 12, 11, 10, 9, 8}, {14, 0, 1, 3, 6, 10, 10, 9},
	{13, 1, 2, 4, 7, 11, 11, 10},   {12, 3, 4, 5, 8, 12, 12, 11},
	{11, 6, 7, 8, 9, 13, 13, 12},   {10, 10, 11, 12, 13, 14, 14, 13},
	{9, 10, 11, 12, 13, 14, 15, 14}, {8, 9, 10, 11, 12, 13, 14, 15}};

static const u8 return_map6[16][16] = {
	{0, 1, 2, 3, 4, 5, 3, 4, 4, 5, 5, 5, 5, 5, 5, 5}, {1, 0, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3},
	{2, 1, 2, 4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3}, {3, 3, 4, 5, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4},
	{4, 3, 4, 4, 5, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4}, {5, 3, 4, 4, 4, 5, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4},
	{3, 3, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 4, 4, 4, 4}, {4, 3, 4, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 4, 4, 4},
	{4, 3, 4, 4, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 4, 4}, {5, 3, 4, 4, 4, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 4},
	{5, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4}, {5, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 4, 4, 4},
	{5, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 4, 4}, {5, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 4},
	{5, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5}, {5, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5}};

static int absolute(int v) { return v < 0 ? -v : v; }

static void old_next(Laz *z, Point *p)
{
	Old *o = z->old;
	State *st = &z->st;
	Coder *c = &z->xy;
	u32 changed = symbol(st, c, &o->changed, 64), r, n, m, k, i;
	int l, d;
	/* last[14] return bits, 15 class, 16 angle, 17 user data, 18 source */
	if (changed & 32)
		o->last[14] = (u8)symbol(st, c, &o->bits[o->last[14]], 256);
	r = o->last[14] & 7;
	n = o->last[14] >> 3 & 7;
	m = return_map[n][r];
	l = absolute((int)n - (int)r);
	if (changed & 16)
		o->last_intensity[m] = integer(st, c, &o->intensity, 16, o->last_intensity[m], m < 3 ? m : 3);
	if (changed & 8)
		o->last[15] = (u8)symbol(st, c, &o->cls[o->last[15]], 256);
	if (changed & 4)
		o->last[16] = (u8)(o->last[16] + symbol(st, c, &o->angle[o->last[14] >> 6 & 1], 256));
	if (changed & 2)
		o->last[17] = (u8)symbol(st, c, &o->user[o->last[17]], 256);
	if (changed & 1)
	{
		u32 s = integer(st, c, &o->source, 16, rd16(o->last + 18), 0);
		o->last[18] = (u8)s;
		o->last[19] = (u8)(s >> 8);
	}
	d = (int)integer(st, c, &o->dx, 32, (u32)o->mx[m].v[2], n == 1);
	o->x = (int)((u32)o->x + (u32)d);
	median_add(&o->mx[m], d);
	k = o->dx.k;
	d = (int)integer(st, c, &o->dy, 32, (u32)o->my[m].v[2], (n == 1) + (k < 20 ? k & ~1u : 20));
	o->y = (int)((u32)o->y + (u32)d);
	median_add(&o->my[m], d);
	k = (o->dx.k + o->dy.k) / 2;
	o->zz = (int)integer(st, c, &o->z, 32, (u32)o->height[l], (n == 1) + (k < 18 ? k & ~1u : 18));
	o->height[l] = o->zz;

	if (z->has_time)
		time_next(st, c, o);
	if (z->has_rgb)
		rgb_next(st, c, &o->rgb, o->c, o->c);
	for (i = 0; i < z->extra; i++)
		o->last_extra[i] = (u8)(o->last_extra[i] + symbol(st, c, &o->extra[i], 256));

	p->x = o->x;
	p->y = o->y;
	p->z = o->zz;
	p->cls = o->last[15] & 31;
	p->withheld = o->last[15] >> 7;
	for (i = 0; i < 3; i++)
		p->rgb[i] = (unsigned short)o->c[i];
}

static void channel_start(Channel *c)
{
	int i;
	memset(c->mx, 0, sizeof(c->mx));
	memset(c->my, 0, sizeof(c->my));
	for (i = 0; i < 12; i++)
		c->mx[i].high = c->my[i].high = 1;
	c->used = c->rgb_used = c->time_changed = 0;
}

static void new_next(Laz *z, Point *p)
{
	State *st = &z->st;
	Channel *b = &z->ch[z->channel], *c;
	u32 changed = symbol(st, &z->xy, &b->changed[(b->r == 1) | (b->r >= b->n) << 1 | (b->time_changed != 0) << 2], 128);
	u32 n, r, ctx, k, i;
	int d, time = changed >> 4 & 1;
	if (changed & 64)
		z->channel = (int)((u32)z->channel + symbol(st, &z->xy, &b->channel, 3) + 1) & 3;
	c = &z->ch[z->channel];
	if (!c->used)
	{
		c->used = 1;
		c->x = b->x;
		c->y = b->y;
		c->zz = b->zz;
		c->n = b->n;
		c->r = b->r;
		c->klass = b->klass;
		c->flag = b->flag;
		for (i = 0; i < 8; i++)
			c->lz[i] = b->zz;
	}
	n = c->n;
	r = c->r;
	if (changed & 4)
		n = symbol(st, &z->xy, &c->nr[n], 16);
	if ((changed & 3) == 1)
		r = (r + 1) & 15;
	else if ((changed & 3) == 2)
		r = (r + 15) & 15;
	else if ((changed & 3) == 3)
		r = time ? symbol(st, &z->xy, &c->rn[r], 16) : (r + symbol(st, &z->xy, &c->rn_same, 13) + 2) & 15;
	c->n = n;
	c->r = r;

	ctx = (u32)return_map6[n][r] << 1 | (u32)time;
	d = (int)integer(st, &z->xy, &c->dx, 32, (u32)c->mx[ctx].v[2], n == 1);
	c->x = (int)((u32)c->x + (u32)d);
	median_add(&c->mx[ctx], d);
	k = c->dx.k;
	d = (int)integer(st, &z->xy, &c->dy, 32, (u32)c->my[ctx].v[2], (n == 1) | (k < 20 ? k & ~1u : 20));
	c->y = (int)((u32)c->y + (u32)d);
	median_add(&c->my[ctx], d);
	if (z->zc.on)
	{
		int l = absolute((int)n - (int)r);
		k = (c->dx.k + c->dy.k) / 2;
		l = l > 7 ? 7 : l;
		c->zz = (int)integer(st, &z->zc, &c->z, 32, (u32)c->lz[l], (n == 1) | (k < 18 ? k & ~1u : 18));
		c->lz[l] = c->zz;
	}
	if (z->clsc.on)
		c->klass = symbol(st, &z->clsc, &c->cls[(r == 1 && r >= n) | (c->klass & 31) << 1], 256);
	if (z->flagc.on)
		c->flag = symbol(st, &z->flagc, &c->flags[c->flag], 64);
	c->time_changed = time;
	p->x = c->x;
	p->y = c->y;
	p->z = c->zz;
	p->cls = (u8)c->klass;
	p->withheld = c->flag >> 2 & 1;

	if (z->has_rgb)
	{
		Channel *from = &z->ch[z->rgb_channel];
		/* Version 3 has two slips which its files depend on: the colours of a
		 * point go by channel 0 unless the channel has just changed, and after
		 * a change they go on from the other channel's colour, replacing it. */
		int to = z->version > 3 || changed & 64 ? z->channel : 0;
		c = &z->ch[to];
		if (z->rgb_channel != to)
		{
			if (!c->rgb_used)
			{
				c->rgb_used = 1;
				memcpy(c->c, from->c, sizeof(c->c));
				from = c;
			}
			else if (z->version > 3)
				from = c;
			z->rgb_channel = to;
		}
		if (z->rgbc.on)
			rgb_next(st, &z->rgbc, &c->rgb, from->c, from->c);
		for (i = 0; i < 3; i++)
			p->rgb[i] = (unsigned short)from->c[i];
	}
}

/* A point as LAS stores it. */
static void raw_point(const u8 *b, int layered, size_t rgb_at, Point *p)
{
	int i;
	p->x = (int)rd32(b);
	p->y = (int)rd32(b + 4);
	p->z = (int)rd32(b + 8);
	p->cls = layered ? b[16] : b[15] & 31;
	p->withheld = layered ? b[15] >> 2 & 1 : b[15] >> 7;
	for (i = 0; i < 3; i++)
		p->rgb[i] = rgb_at ? (unsigned short)rd16(b + rgb_at + 2 * i) : 0;
}

/* The first point of a chunk, and the state all the others start from. */
static int chunk_start(Laz *z, const u8 *b, const u8 *end, Point *p)
{
	int i;
	z->st.chunk++;
	if ((size_t)(end - b) < z->raw)
		return MESH_ERR_BITSTREAM;
	raw_point(b, z->layered, z->has_rgb ? z->rgb_at : 0, p);
	if (z->layered)
	{
		static const u8 kept[9] = {1, 2, 3, 4, 0, 0, 0, 0, 0};
		Channel *c;
		const u8 *sizes = b + z->raw + 4, *at;
		size_t layers = 9 + (z->has_rgb ? 1 : 0), k;
		/* the layers after the colours are not needed, but their sizes are there */
		size_t all = layers + (z->has_rgb == 2 ? 1 : 0) + z->extra;
		for (i = 0; i < 4; i++)
			channel_start(&z->ch[i]);
		z->channel = z->rgb_channel = b[15] >> 4 & 3;
		c = &z->ch[z->channel];
		c->used = c->rgb_used = 1;
		c->x = p->x;
		c->y = p->y;
		c->zz = p->z;
		c->r = b[14] & 15;
		c->n = b[14] >> 4;
		c->klass = b[16];
		c->flag = (b[15] & 15) | (b[15] >> 6) << 4;
		for (i = 0; i < 8; i++)
			c->lz[i] = p->z;
		for (i = 0; i < 3; i++)
			c->c[i] = p->rgb[i];
		z->xy.on = z->zc.on = z->clsc.on = z->flagc.on = z->rgbc.on = 0;
		if ((size_t)(end - b) - z->raw < 4)
			return (size_t)(end - b) == z->raw ? MESH_OK : MESH_ERR_BITSTREAM;
		if ((size_t)(end - sizes) / 4 < all)
			return MESH_ERR_BITSTREAM;
		at = sizes + all * 4;
		for (k = 0; k < layers; k++)
		{
			size_t size = rd32(sizes + 4 * k);
			Coder *to = k == 9 ? &z->rgbc : kept[k] == 1 ? &z->xy : kept[k] == 2 ? &z->zc : kept[k] == 3 ? &z->clsc :
			            kept[k] == 4 ? &z->flagc : NULL;
			if (size > (size_t)(end - at))
				return MESH_ERR_BITSTREAM;
			if (to && size)
				coder_start(to, at, at + size);
			at += size;
		}
		if (!z->xy.on)
			coder_start(&z->xy, end, end);
	}
	else
	{
		Old *o = z->old;
		size_t at = 20;
		memcpy(o->last, b, 20);
		o->x = p->x;
		o->y = p->y;
		o->zz = p->z;
		memset(o->last_intensity, 0, sizeof(o->last_intensity));
		memset(o->height, 0, sizeof(o->height));
		memset(o->mx, 0, sizeof(o->mx));
		memset(o->my, 0, sizeof(o->my));
		for (i = 0; i < 16; i++)
			o->mx[i].high = o->my[i].high = 1;
		memset(o->times, 0, sizeof(o->times));
		memset(o->time_diff, 0, sizeof(o->time_diff));
		memset(o->extreme, 0, sizeof(o->extreme));
		o->tl = o->tn = 0;
		if (z->has_time)
		{
			o->times[0] = rd64(b + at);
			at += 8;
		}
		for (i = 0; i < 3; i++)
			o->c[i] = p->rgb[i];
		if (z->has_rgb)
			at += 6;
		if (z->extra)
			memcpy(o->last_extra, b + at, z->extra);
		coder_start(&z->xy, b + z->raw, end);
	}
	return MESH_OK;
}

static void rgb_free(RgbModel *m)
{
	model_free(&m->used, 1);
	model_free(m->diff, 6);
}

static void laz_free(Laz *z)
{
	int i;
	if (z->old)
	{
		Old *o = z->old;
		model_free(&o->changed, 1);
		model_free(o->bits, 256);
		model_free(o->cls, 256);
		model_free(o->angle, 2);
		model_free(o->user, 256);
		model_free(&o->time_multi, 1);
		model_free(&o->time_0diff, 1);
		integer_free(&o->intensity);
		integer_free(&o->source);
		integer_free(&o->dx);
		integer_free(&o->dy);
		integer_free(&o->z);
		integer_free(&o->time);
		rgb_free(&o->rgb);
		if (o->extra)
			model_free(o->extra, z->extra);
		free(o->extra);
		free(o->last_extra);
		free(o);
	}
	if (z->ch)
	{
		for (i = 0; i < 4; i++)
		{
			Channel *c = &z->ch[i];
			model_free(c->changed, 8);
			model_free(&c->channel, 1);
			model_free(&c->rn_same, 1);
			model_free(c->nr, 16);
			model_free(c->rn, 16);
			model_free(c->cls, 64);
			model_free(c->flags, 64);
			integer_free(&c->dx);
			integer_free(&c->dy);
			integer_free(&c->z);
			rgb_free(&c->rgb);
		}
		free(z->ch);
	}
}

/* ------------------------------------------------------------------------- */
/* The file                                                                  */
/* ------------------------------------------------------------------------- */

typedef struct
{
	Mesh *m;
	const unsigned char *data;
	size_t size;
	double scale[3];
	double height;         /* of a unit, when the others are degrees */
	int first[3];          /* coordinates are too large for floats as they are */
	unsigned long long seen, every;
	int started;
	int noise;             /* points known to be wrong are kept, for want of others */
	int rgb_at;
	u32 most;              /* the largest colour value */
} Cloud;

static int cloud_add(Cloud *c, const Point *p)
{
	MeshVertex *v;
	int i, err;
	const int at[3] = {p->x, p->y, p->z};
	if (c->seen++ % c->every)
		return MESH_OK;
	/* class 7 and 18 are noise: birds, echoes, points far below the ground */
	if (!c->noise && (p->withheld || p->cls == 7 || p->cls == 18))
		return MESH_OK;
	err = mesh_add_vertices(c->m, 1, &v);
	if (err != MESH_OK)
		return err;
	if (!c->started)
		memcpy(c->first, at, sizeof(at));
	c->started = 1;
	for (i = 0; i < 3; i++)
	{
		v->p[i] = (float)(((double)at[i] - c->first[i]) * c->scale[i]);
		/* 16 bits, kept in the normal until it is known what they span */
		v->n[i] = p->rgb[i];
		if (p->rgb[i] > c->most)
			c->most = p->rgb[i];
	}
	return MESH_OK;
}

/* Without colours the height gives one, from blue to red, the 1 % of points
 * at each end apart: one stray point would leave all the others alike. */
int mesh_color_by_height(Mesh *m)
{
	static const unsigned char ramp[6][3] = {{49, 74, 158}, {42, 140, 190}, {70, 170, 110}, {225, 200, 70}, {230, 130, 50}, {190, 45, 45}};
	float lo = m->v[0].p[2], hi = lo;
	size_t i, k, n;
	size_t *bins = calloc(1024, sizeof(size_t));
	double from, to;
	if (!bins)
		return MESH_ERR_MEMORY;
	for (i = 0; i < m->nv; i++)
	{
		lo = m->v[i].p[2] < lo ? m->v[i].p[2] : lo;
		hi = m->v[i].p[2] > hi ? m->v[i].p[2] : hi;
	}
	from = lo;
	to = hi;
	if (hi > lo)
	{
		for (i = 0; i < m->nv; i++)
			bins[(size_t)(((double)m->v[i].p[2] - lo) / ((double)hi - lo) * 1023)]++;
		for (k = n = 0; k < 1023 && (n += bins[k]) <= m->nv / 100; k++)
			from = lo + (k + 1) / 1023.0 * ((double)hi - lo);
		for (k = 1023, n = 0; k > 0 && (n += bins[k]) <= m->nv / 100; k--)
			to = lo + k / 1023.0 * ((double)hi - lo);
	}
	free(bins);
	for (i = 0; i < m->nv; i++)
	{
		double t = to > from ? (m->v[i].p[2] - from) / (to - from) * 5 : 2.5;
		int s, j;
		t = t < 0 ? 0 : t > 5 ? 5 : t;
		s = t >= 5 ? 4 : (int)t;
		for (j = 0; j < 3; j++)
			m->v[i].c[j] = (unsigned char)(ramp[s][j] + (t - s) * (ramp[s + 1][j] - ramp[s][j]) + 0.5);
	}
	return MESH_OK;
}

/* Looks for one variable length record; NULL if there is none. */
static const u8 *find_record(const u8 *data, size_t size, const char *user, u32 id, size_t *length)
{
	size_t at = rd16(data + 94);
	u32 n = rd32(data + 100);
	while (n-- && at <= size && size - at >= 54)
	{
		size_t len = rd16(data + at + 20);
		if (size - at - 54 < len)
			break;
		if (rd16(data + at + 18) == id && !strncmp((const char *)data + at + 2, user, 16))
		{
			*length = len;
			return data + at + 54;
		}
		at += 54 + len;
	}
	return NULL;
}

/* Whether x and y are a longitude and a latitude: the height, in metres, would
 * then be a needle a hundred thousand times too high. */
static int in_degrees(const u8 *data, size_t size)
{
	size_t len, i;
	const u8 *r = find_record(data, size, "LASF_Projection", 34735, &len);
	if (r && len >= 8)
		for (i = 8; i + 8 <= len; i += 8)
			if (rd16(r + i) == 1024 && !rd16(r + i + 2))
				return rd16(r + i + 6) == 2;
	r = find_record(data, size, "LASF_Projection", 2112, &len);
	return r && len >= 6 && (!memcmp(r, "GEOGCS", 6) || !memcmp(r, "GEOGCR", 6) || !memcmp(r, "GEODCR", 6));
}

static int read_plain(Cloud *c, size_t at, size_t length, int layered, unsigned long long n)
{
	unsigned long long i;
	int err = MESH_OK;
	for (i = 0; i < n && err == MESH_OK; i++, at += length)
	{
		Point p;
		raw_point(c->data + at, layered, (size_t)c->rgb_at, &p);
		err = cloud_add(c, &p);
	}
	return err;
}

static int laz_open(Laz *z, const u8 *r, size_t len, int layered, size_t length, u32 *how, u32 *chunk)
{
	u32 items, i;
	size_t raw = 0;
	if (!r || len < 34)
		return MESH_ERR_BITSTREAM;
	*how = rd16(r);
	*chunk = rd32(r + 12);
	items = rd16(r + 32);
	if ((len - 34) / 6 < items)
		return MESH_ERR_BITSTREAM;
	if (*how < 1 || *how > 3 || rd16(r + 2) || (*how == 3) != layered)
		return MESH_ERR_VARIANT;
	z->layered = layered;
	for (i = 0; i < items; i++)
	{
		u32 type = rd16(r + 34 + 6 * i), size = rd16(r + 36 + 6 * i), version = rd16(r + 38 + 6 * i);
		int ok;
		if (!layered)
		{
			/* the point, the time, the colours, the other bytes */
			ok = type == 6 ? !i && size == 20 : type == 7 ? i == 1 && size == 8 : type == 8 ? i && !z->has_rgb && !z->extra && size == 6 :
			     type == 0 ? i && !z->extra && size : 0;
			ok = ok && version == 2;
		}
		else
			ok = (type == 10 ? !i && size == 30 : type == 11 ? i == 1 && size == 6 : type == 12 ? i == 1 && size == 8 :
			      type == 13 ? i && size == 29 : type == 14 ? i && size : 0) && (version == 3 || version == 4);
		if (!ok)
			return MESH_ERR_VARIANT;
		z->version = (int)version;
		if (type == 7)
			z->has_time = 1;
		else if (type == 8 || type == 11 || type == 12)
		{
			z->has_rgb = type == 12 ? 2 : 1;
			z->rgb_at = raw;
		}
		else if (type == 13)
			z->extra += 1;     /* a single layer */
		else if (type == 0 || type == 14)
			z->extra += size;
		raw += size;
	}
	if (!items || raw != length)
		return MESH_ERR_BITSTREAM;
	z->raw = raw;
	if (layered)
		z->ch = calloc(4, sizeof(Channel));
	else
	{
		z->old = calloc(1, sizeof(Old));
		if (z->old && z->extra)
		{
			z->old->extra = calloc(z->extra, sizeof(Model));
			z->old->last_extra = calloc(z->extra, 1);
			if (!z->old->extra || !z->old->last_extra)
				return MESH_ERR_MEMORY;
		}
	}
	return z->ch || z->old ? MESH_OK : MESH_ERR_MEMORY;
}

static int read_chunk(Cloud *c, Laz *z, size_t from, size_t to, unsigned long long n)
{
	Point p;
	int err = chunk_start(z, c->data + from, c->data + to, &p);
	memset(&p.rgb, 0, z->has_rgb ? 0 : sizeof(p.rgb));
	while (err == MESH_OK)
	{
		err = cloud_add(c, &p);
		if (err != MESH_OK || !--n)
			break;
		if (z->layered)
			new_next(z, &p);
		else
			old_next(z, &p);
		if (z->st.failed || z->xy.over > 8)
			err = MESH_ERR_BITSTREAM;
	}
	return err;
}

static int read_packed(Cloud *c, size_t at, size_t length, int layered, unsigned long long n)
{
	Laz z;
	State st = {1, 0};
	Coder table;
	IntModel *sizes = NULL;
	size_t len = 0, end;
	const u8 *r = find_record(c->data, c->size, "laszip encoded", 22204, &len);
	u32 how = 0, chunk = 0, chunks, i, count = 0, bytes = 0;
	unsigned long long where;
	int err;
	memset(&z, 0, sizeof(z));
	err = laz_open(&z, r, len, layered, length, &how, &chunk);
	if (err != MESH_OK)
		goto done;
	if (how == 1)
	{
		err = read_chunk(c, &z, at, c->size, n);
		goto done;
	}
	err = MESH_ERR_BITSTREAM;
	if (c->size - at < 8)
		goto done;
	where = rd64(c->data + at);
	if (where == ~0ull)          /* written without going back: it is at the end */
		where = rd64(c->data + c->size - 8);
	at += 8;
	if (where < at || where > c->size || c->size - where < 8 || rd32(c->data + where))
		goto done;
	end = (size_t)where;
	chunks = rd32(c->data + where + 4);
	sizes = calloc(1, sizeof(*sizes));
	if (!sizes)
	{
		err = MESH_ERR_MEMORY;
		goto done;
	}
	coder_start(&table, c->data + end + 8, c->data + c->size);
	for (i = 0, err = MESH_OK; i < chunks && n && err == MESH_OK; i++)
	{
		unsigned long long here = chunk;
		if (chunk == 0xFFFFFFFFu)
			here = count = integer(&st, &table, sizes, 32, count, 0);
		bytes = integer(&st, &table, sizes, 32, bytes, 1);
		if (st.failed)
			err = MESH_ERR_MEMORY;
		else if (bytes > end - at || (!here && chunk != 0xFFFFFFFFu))
			err = MESH_ERR_BITSTREAM;
		else if (here)
		{
			if (here > n)
				here = n;
			err = read_chunk(c, &z, at, at + bytes, here);
			n -= here;
			at += bytes;
		}
	}
	if (err == MESH_OK && n)
		err = MESH_ERR_BITSTREAM;
	integer_free(sizes);
	free(sizes);
done:
	laz_free(&z);
	return err;
}

/* COPC keeps the points in cells that each halve the ones above, and says where
 * each cell is: a few levels are enough to draw a survey, and the others are not
 * decompressed. */
#define ENOUGH_POINTS 1500000
#define MAX_CELLS 4000000
#define MAX_LEVELS 32

typedef struct { unsigned long long at; u32 bytes, points, level; } Cell;

static int by_place(const void *a, const void *b)
{
	const Cell *x = a, *y = b;
	return x->at < y->at ? -1 : x->at > y->at;
}

/* The cells of the first levels that have enough points; 0 when the file does
 * not say, or says something that does not hold. */
static size_t find_cells(const Cloud *c, Cell **cells, unsigned long long *points)
{
	size_t len = 0, n = 0, done = 0, cap = 0, pages = 0, i;
	const u8 *r = find_record(c->data, c->size, "copc", 1, &len);
	unsigned long long levels[MAX_LEVELS] = {0}, total = 0;
	u32 deep = 0;
	int err;
	*cells = NULL;
	if (!r || len < 160)
		return 0;
	/* (a page of cells is itself listed among the cells, without points) */
	err = mesh_grow((void **)cells, &cap, 0, 1, sizeof(Cell));
	if (err != MESH_OK)
		return 0;
	(*cells)[n].at = rd64(r + 40);
	(*cells)[n].bytes = (u32)rd64(r + 48);
	(*cells)[n].points = 0xFFFFFFFFu;
	(*cells)[n++].level = 0;
	for (done = 0; done < n; done++)
	{
		const Cell page = (*cells)[done];
		const u8 *e;
		if (page.points != 0xFFFFFFFFu)
			continue;
		if (page.at > c->size || page.bytes > c->size - page.at || page.bytes % 32 || ++pages > 100000)
			return 0;
		e = c->data + page.at;
		for (i = 0; i < page.bytes / 32; i++, e += 32)
		{
			Cell cell;
			cell.level = rd32(e);
			cell.at = rd64(e + 16);
			cell.bytes = rd32(e + 24);
			cell.points = rd32(e + 28);
			if (!cell.points)
				continue;
			if (cell.level >= MAX_LEVELS || cell.at > c->size || cell.bytes > c->size - cell.at || n >= MAX_CELLS)
				return 0;
			if (cell.points != 0xFFFFFFFFu)
			{
				if (cell.points > 0x7FFFFFFFu)
					return 0;
				levels[cell.level] += cell.points;
			}
			if (mesh_grow((void **)cells, &cap, n, 1, sizeof(Cell)) != MESH_OK)
				return 0;
			(*cells)[n++] = cell;
		}
	}
	for (deep = 0; deep < MAX_LEVELS; deep++)
	{
		total += levels[deep];
		if (total >= ENOUGH_POINTS)
			break;
	}
	for (i = done = 0; i < n; i++)
		if ((*cells)[i].points != 0xFFFFFFFFu && (*cells)[i].level <= deep)
			(*cells)[done++] = (*cells)[i];
	qsort(*cells, done, sizeof(Cell), by_place);
	*points = total;
	return done;
}

static int read_cells(Cloud *c, const Cell *cells, size_t n, size_t length, int layered)
{
	Laz z;
	size_t len = 0, i;
	const u8 *r = find_record(c->data, c->size, "laszip encoded", 22204, &len);
	u32 how = 0, chunk = 0;
	int err;
	memset(&z, 0, sizeof(z));
	err = laz_open(&z, r, len, layered, length, &how, &chunk);
	for (i = 0; i < n && err == MESH_OK; i++)
		err = read_chunk(c, &z, (size_t)cells[i].at, (size_t)cells[i].at + cells[i].bytes, cells[i].points);
	laz_free(&z);
	return err;
}

int mesh_load_las(Mesh *m, const unsigned char *data, size_t size)
{
	/* the shortest record of each format, and where its colours are */
	static const u8 shortest[11] = {20, 28, 26, 34, 57, 63, 30, 36, 38, 59, 67}, colors[11] = {0, 0, 20, 28, 0, 28, 0, 30, 30, 0, 30};
	Cloud c;
	size_t at, length, i;
	unsigned long long n;
	int format, packed, err = MESH_OK, pass;
	Cell *cells = NULL;
	size_t ncells = 0;
	memset(&c, 0, sizeof(c));
	if (size < 227 || memcmp(data, "LASF", 4))
		return MESH_ERR_BITSTREAM;
	if (data[24] != 1)
		return MESH_ERR_VARIANT;
	at = rd32(data + 96);
	length = rd16(data + 105);
	packed = data[104] >> 6;
	format = data[104] & 63;
	if (packed == 3 || format > 10)
		return MESH_ERR_VARIANT;
	n = rd32(data + 107);
	if (data[25] >= 4 && rd16(data + 94) >= 255 && size >= 255 && rd64(data + 247))
		n = rd64(data + 247);
	if (at > size || length < shortest[format])
		return MESH_ERR_BITSTREAM;
	if (!n)
		return MESH_ERR_EMPTY;
	if (!packed && n > (size - at) / length)
	{
		/* cut short: what is there is drawn */
		n = (size - at) / length;
		if (!n)
			return MESH_ERR_BITSTREAM;
	}
	c.m = m;
	c.data = data;
	c.size = size;
	c.rgb_at = colors[format];
	c.every = (n + MAX_POINTS - 1) / MAX_POINTS;
	for (i = 0; i < 3; i++)
	{
		c.scale[i] = rdf64(data + 131 + 8 * i);
		if (!(fabs(c.scale[i]) > 0 && fabs(c.scale[i]) < 1e10))
			return MESH_ERR_BITSTREAM;
	}
	if (in_degrees(data, size))
	{
		double lat = (rdf64(data + 187) + rdf64(data + 195)) / 2;   /* maximum and minimum of y */
		if (fabs(lat) < 89)
			c.scale[0] *= 111320 * cos(lat * 3.14159265358979323846 / 180);
		c.scale[1] *= 111320;
	}
	if (packed && n > MAX_POINTS)
	{
		unsigned long long some = 0;
		ncells = find_cells(&c, &cells, &some);
		if (ncells)
		{
			n = some;
			c.every = (n + MAX_POINTS - 1) / MAX_POINTS;
		}
	}
	err = mesh_grow((void **)&m->v, &m->cv, 0, (size_t)(n / c.every) + 1, sizeof(MeshVertex));
	for (pass = 0; pass < 2 && err == MESH_OK && !m->nv; pass++)
	{
		c.noise = pass;
		c.seen = 0;
		err = ncells ? read_cells(&c, cells, ncells, length, format > 5) : packed ? read_packed(&c, at, length, format > 5, n) : read_plain(&c, at, length, format > 5, n);
	}
	free(cells);
	if (err != MESH_OK)
		return err;
	if (!m->nv)
		return MESH_ERR_EMPTY;
	m->z_up = 1;
	m->colored = 1;
	if (!c.most)
		err = mesh_color_by_height(m);
	for (i = 0; i < m->nv; i++)
	{
		MeshVertex *v = &m->v[i];
		int j;
		for (j = 0; j < 3; j++)
		{
			/* 16 bits, though many files put 8 there */
			if (c.most)
				v->c[j] = (unsigned char)(c.most > 255 ? (u32)v->n[j] >> 8 : (u32)v->n[j]);
			v->n[j] = 0;
		}
	}
	return err;
}
