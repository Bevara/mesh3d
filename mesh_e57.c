/*
 *  E57 (ASTM E2807): the clouds of points of laser scanners, one per place where
 *  the scanner stood - see mesh3d.h. C library only.
 *
 *  Written from the standard's description of the format. A file is made of pages
 *  of which the last 4 bytes are a checksum (not verified here); once these are
 *  out, there is an XML text that describes the scans, and for each scan packets
 *  of binary data, in which every property of the points has a stream of its own.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

/* Above this, one point out of n is drawn: the picture has fewer dots. */
#define MAX_POINTS 3000000
#define MAX_STREAMS 64
#define MAX_DEPTH 32
#define MAX_XML (256u << 20)

typedef unsigned char u8;
typedef unsigned long long u64;

static unsigned int rd16(const u8 *p) { return p[0] | (unsigned int)p[1] << 8; }
static unsigned int rd32(const u8 *p) { return rd16(p) | rd16(p + 2) << 16; }
static u64 rd64(const u8 *p) { return rd32(p) | (u64)rd32(p + 4) << 32; }

/* ---- the pages ---- */

typedef struct
{
	const u8 *data;
	size_t size;
	u64 page;    /* with its checksum */
	u64 length;  /* without the checksums */
} File;

/* Offsets are given with the checksums in, lengths without. */
static u64 without_checksums(const File *f, u64 at)
{
	return at / f->page * (f->page - 4) + (at % f->page < f->page - 4 ? at % f->page : f->page - 4);
}

static int copy(const File *f, u64 at, size_t n, u8 *to)
{
	const u64 full = f->page - 4;
	if (at > f->length || n > f->length - at)
		return 0;
	while (n)
	{
		const u64 in = at % full;
		size_t part = (size_t)(full - in);
		if (part > n)
			part = n;
		memcpy(to, f->data + at / full * f->page + in, part);
		to += part;
		at += part;
		n -= part;
	}
	return 1;
}

/* ---- the XML ---- */

typedef struct
{
	const char *p, *end;
} Text;

typedef enum { TAG_END = 0, TAG_OPEN, TAG_CLOSE, TAG_ALONE } TagKind;

typedef struct
{
	TagKind kind;
	Text name, attributes;
	Text value;              /* what follows the tag, up to the next one */
} Tag;

static int is(Text t, const char *s)
{
	const size_t n = strlen(s);
	return (size_t)(t.end - t.p) == n && !memcmp(t.p, s, n);
}

static const char *after(Text t, const char *s)
{
	const size_t n = strlen(s);
	const char *p;
	for (p = t.p; (size_t)(t.end - p) >= n; p++)
	{
		p = memchr(p, s[0], (size_t)(t.end - p) - n + 1);
		if (!p)
			break;
		if (!memcmp(p, s, n))
			return p + n;
	}
	return NULL;
}

static Tag next_tag(Text *t)
{
	Tag g;
	memset(&g, 0, sizeof(g));
	for (;;)
	{
		const char *p = memchr(t->p, '<', (size_t)(t->end - t->p)), *q;
		char quote = 0;
		if (!p || t->end - p < 3)
			return g;
		t->p = p + 1;
		if (p[1] == '!' || p[1] == '?')
		{
			const char *s = p[1] == '?' ? "?>" : t->end - p > 9 && !memcmp(p, "<![CDATA[", 9) ? "]]>" : p[2] == '-' ? "-->" : ">";
			if (!(p = after(*t, s)))
				return g;
			t->p = p;
			continue;
		}
		for (q = p + 1; q < t->end && (quote || *q != '>'); q++)
			if (quote ? *q == quote : *q == '"' || *q == '\'')
				quote = quote ? 0 : *q;
		if (q == t->end)
			return g;
		g.kind = p[1] == '/' ? TAG_CLOSE : q[-1] == '/' ? TAG_ALONE : TAG_OPEN;
		g.name.p = p + (g.kind == TAG_CLOSE ? 2 : 1);
		for (p = g.name.p; p < q && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != '/'; p++)
			;
		g.name.end = g.attributes.p = p;
		g.attributes.end = q;
		t->p = g.value.p = q + 1;
		p = memchr(t->p, '<', (size_t)(t->end - t->p));
		g.value.end = p ? p : t->end;
		return g;
	}
}

/* The text of an attribute; an empty one when it is not there. */
static Text attribute(const Tag *g, const char *name)
{
	const size_t n = strlen(name);
	Text a = g->attributes, r = {0, 0};
	const char *p, *q;
	while ((p = after(a, name)))
	{
		a.p = p;
		if (p - n > g->attributes.p && (unsigned char)p[-1 - (long)n] > ' ')
			continue;        /* the end of a longer name */
		while (p < a.end && (unsigned char)*p <= ' ')
			p++;
		if (p == a.end || *p++ != '=')
			continue;
		while (p < a.end && (unsigned char)*p <= ' ')
			p++;
		if (p == a.end || (*p != '"' && *p != '\''))
			continue;
		q = memchr(p + 1, *p, (size_t)(a.end - p - 1));
		if (!q)
			continue;
		r.p = p + 1;
		r.end = q;
		return r;
	}
	return r;
}

static double real(Text t, double missing)
{
	const char *p = t.p;
	double v;
	return t.p && mesh_number(&p, t.end, &v) && v > -1e300 && v < 1e300 ? v : missing;
}

/* 64 bits do not fit in a double. */
static long long whole(Text t, long long missing)
{
	const char *p = t.p;
	u64 v = 0;
	int minus = 0, digits = 0;
	while (p < t.end && (unsigned char)*p <= ' ')
		p++;
	if (p < t.end && (*p == '-' || *p == '+'))
		minus = *p++ == '-';
	for (; p < t.end && *p >= '0' && *p <= '9'; p++, digits++)
	{
		if (v > 922337203685477580ull)
			return minus ? -0x7FFFFFFFFFFFFFFFll - 1 : 0x7FFFFFFFFFFFFFFFll;
		v = v * 10 + (u64)(*p - '0');
	}
	if (!digits)
		return missing;
	if (v > 0x7FFFFFFFFFFFFFFFull)
		return minus ? -0x7FFFFFFFFFFFFFFFll - 1 : 0x7FFFFFFFFFFFFFFFll;
	return minus ? -(long long)v : (long long)v;
}

/* ---- the scans ---- */

typedef enum { X = 0, Y, Z, RANGE, AZIMUTH, ELEVATION, RED, GREEN, BLUE, GLOW, BAD_PLACE, BAD_ANGLE, BAD_COLOR, BAD_GLOW, ROLES, NONE = ROLES } Role;

static const char *const role_names[ROLES] = {
	"cartesianX", "cartesianY", "cartesianZ", "sphericalRange", "sphericalAzimuth", "sphericalElevation",
	"colorRed", "colorGreen", "colorBlue", "intensity", "cartesianInvalidState", "sphericalInvalidState",
	"isColorInvalid", "isIntensityInvalid"};

typedef struct
{
	Role role;
	int bits;                /* per value: 32 or 64 for a float, or those of an integer */
	int is_float, is_text;
	long long minimum;
	double low, high;        /* of the declared range */
	double scale, offset;
	u8 *q;                   /* bytes that wait for the other streams */
	size_t have, room;
	unsigned int bit;        /* the first bit of q not read yet */
} Stream;

typedef struct
{
	double turn[4], shift[3];        /* w, x, y, z */
	double limits[4][2];             /* red, green, blue, intensity: 0,0 if not given */
	u64 at, count;
	Stream s[MAX_STREAMS];
	int n, too_many;
	Stream *of[ROLES];
} Scan;

typedef struct
{
	Mesh *m;
	u64 every, seen;
	double origin[3];
	int placed, colors, glows;
} Cloud;

static void scan_start(Scan *c)
{
	memset(c, 0, sizeof(*c));
	c->turn[0] = 1;
}

static void scan_free(Scan *c)
{
	int i;
	for (i = 0; i < c->n; i++)
		free(c->s[i].q);
	c->n = 0;
}

static void add_stream(Scan *c, const Tag *g, Text type)
{
	Stream *s;
	int i;
	if (c->n == MAX_STREAMS)
	{
		c->too_many = 1;
		return;
	}
	s = &c->s[c->n++];
	s->role = NONE;
	for (i = 0; i < ROLES; i++)
		if (is(g->name, role_names[i]) && !c->of[i])
		{
			s->role = (Role)i;
			c->of[i] = s;
		}
	s->scale = 1;
	if (is(type, "Float"))
	{
		s->is_float = 1;
		s->bits = is(attribute(g, "precision"), "single") ? 32 : 64;
		s->low = real(attribute(g, "minimum"), 0);
		s->high = real(attribute(g, "maximum"), 0);
	}
	else if (is(type, "Integer") || is(type, "ScaledInteger"))
	{
		const long long hi = whole(attribute(g, "maximum"), 0x7FFFFFFFFFFFFFFFll);
		u64 range;
		s->minimum = whole(attribute(g, "minimum"), -0x7FFFFFFFFFFFFFFFll - 1);
		range = hi > s->minimum ? (u64)hi - (u64)s->minimum : 0;
		for (s->bits = 0; range; range >>= 1)
			s->bits++;
		if (is(type, "ScaledInteger"))
		{
			s->scale = real(attribute(g, "scale"), 1);
			s->offset = real(attribute(g, "offset"), 0);
		}
		s->low = s->minimum * s->scale + s->offset;
		s->high = hi * s->scale + s->offset;
	}
	else
		s->is_text = 1;          /* its length is not known: skipped */
	if (s->is_text)
	{
		if (s->role != NONE)
			c->of[s->role] = NULL;
		s->role = NONE;
	}
}

static u64 take_bits(const Stream *s, size_t at)
{
	u64 v = 0;
	int got = 0;
	const u8 *p = s->q + at / 8;
	unsigned int skip = at % 8;
	while (got < s->bits)
	{
		const int part = 8 - (int)skip < s->bits - got ? 8 - (int)skip : s->bits - got;
		v |= (u64)((*p++ >> skip) & ((1u << part) - 1)) << got;
		got += part;
		skip = 0;
	}
	return v;
}

/* The value of the i-th record that waits. */
static double take(const Stream *s, size_t i)
{
	u64 v;
	if (!s->bits)
		return s->low;
	v = take_bits(s, s->bit + i * (size_t)s->bits);
	if (s->is_float)
	{
		if (s->bits == 32)
		{
			const unsigned int w = (unsigned int)v;
			float f;
			memcpy(&f, &w, 4);
			return f;
		}
		else
		{
			double d;
			memcpy(&d, &v, 8);
			return d;
		}
	}
	return (double)(long long)((u64)s->minimum + v) * s->scale + s->offset;
}

static u8 shade(const Scan *c, Role role, double v)
{
	double lo = c->limits[role - RED][0], hi = c->limits[role - RED][1];
	if (!(hi > lo))
	{
		lo = c->of[role]->low;
		hi = c->of[role]->high;
	}
	if (!(hi > lo))              /* floats without a range */
	{
		lo = 0;
		hi = 1;
	}
	v = (v - lo) / (hi - lo);
	return !(v > 0) ? 0 : v >= 1 ? 255 : (u8)(v * 255 + 0.5);
}

/* Some files say that their colours go from 0 to 1, and write them from 0 to
 * 255, or to 65535. */
static void check_colors(Scan *c, size_t n)
{
	double most = 0;
	size_t i;
	int j;
	if (!c->of[RED])
		return;
	for (j = RED; j <= BLUE; j++)
	{
		if (!c->of[j]->is_float || c->limits[j - RED][1] > 1 || (c->limits[j - RED][1] <= 0 && c->of[j]->high > 1))
			return;
		for (i = 0; i < n; i++)
		{
			const double v = take(c->of[j], i);
			if (v > most && v < 65536)
				most = v;
		}
	}
	if (most > 1.5)
		for (j = 0; j < 3; j++)
		{
			c->limits[j][0] = 0;
			c->limits[j][1] = most > 255.5 ? 65535 : 255;
		}
}

static int add_records(Cloud *cloud, const Scan *c, size_t n)
{
	const double w = c->turn[0], a = c->turn[1], b = c->turn[2], d = c->turn[3];
	size_t i;
	int j;
	for (i = 0; i < n; i++)
	{
		double p[3], r[3];
		MeshVertex *v;
		int err;
		if (cloud->seen++ % cloud->every)
			continue;
		if (c->of[BAD_PLACE] && c->of[X] && take(c->of[BAD_PLACE], i) != 0)
			continue;
		if (c->of[X])
			for (j = 0; j < 3; j++)
				p[j] = take(c->of[X + j], i);
		else
		{
			const double range = take(c->of[RANGE], i), az = take(c->of[AZIMUTH], i), el = take(c->of[ELEVATION], i);
			if (c->of[BAD_ANGLE] && take(c->of[BAD_ANGLE], i) != 0)
				continue;
			p[0] = range * cos(el) * cos(az);
			p[1] = range * cos(el) * sin(az);
			p[2] = range * sin(el);
		}
		r[0] = (w * w + a * a - b * b - d * d) * p[0] + 2 * (a * b - w * d) * p[1] + 2 * (a * d + w * b) * p[2] + c->shift[0];
		r[1] = 2 * (a * b + w * d) * p[0] + (w * w + b * b - a * a - d * d) * p[1] + 2 * (b * d - w * a) * p[2] + c->shift[1];
		r[2] = 2 * (a * d - w * b) * p[0] + 2 * (b * d + w * a) * p[1] + (w * w + d * d - a * a - b * b) * p[2] + c->shift[2];
		if (!(fabs(r[0]) < 1e12 && fabs(r[1]) < 1e12 && fabs(r[2]) < 1e12))
			continue;
		if (!cloud->placed)
		{
			/* millions of metres away in a national grid: too far for floats */
			memcpy(cloud->origin, r, sizeof(r));
			cloud->placed = 1;
		}
		err = mesh_add_vertices(cloud->m, 1, &v);
		if (err != MESH_OK)
			return err;
		for (j = 0; j < 3; j++)
		{
			v->p[j] = (float)(r[j] - cloud->origin[j]);
			v->n[j] = 0;
			v->c[j] = 160;
		}
		v->c[3] = 255;
		/* until all are read, the normal holds the intensity and whether there is one */
		if (c->of[RED] && !(c->of[BAD_COLOR] && take(c->of[BAD_COLOR], i) != 0))
		{
			for (j = 0; j < 3; j++)
				v->c[j] = shade(c, (Role)(RED + j), take(c->of[RED + j], i));
			cloud->colors = 1;
		}
		else if (c->of[GLOW] && !(c->of[BAD_GLOW] && take(c->of[BAD_GLOW], i) != 0))
		{
			const double g = take(c->of[GLOW], i);
			if (fabs(g) < 1e30)
			{
				v->n[0] = (float)g;
				v->n[1] = 1;
				cloud->glows = 1;
			}
		}
	}
	return MESH_OK;
}

static int read_points(const File *f, Cloud *cloud, Scan *c)
{
	u8 head[32], *packet;
	u64 at, end, left = c->count;
	int i, err = MESH_OK;

	if (!c->of[X] || !c->of[Y] || !c->of[Z])
		c->of[X] = NULL;
	if (!c->of[X] && !(c->of[RANGE] && c->of[AZIMUTH] && c->of[ELEVATION]))
		return MESH_OK;              /* no place for the points */
	if (!c->of[GREEN] || !c->of[BLUE])
		c->of[RED] = NULL;
	at = without_checksums(f, c->at);
	if (!copy(f, at, 32, head) || head[0] != 1)
		return MESH_ERR_BITSTREAM;
	end = rd64(head + 8);
	end = end > f->length - at ? f->length : at + end;
	at = without_checksums(f, rd64(head + 16));
	packet = malloc(65536 + 8);
	if (!packet)
		return MESH_ERR_MEMORY;
	while (left && at < end && err == MESH_OK)
	{
		size_t size, from, ready;
		int count;
		if (!copy(f, at, 4, packet))
			break;
		size = (size_t)rd16(packet + 2) + 1;
		if (packet[0] != 1)
		{
			/* an index, or a packet left empty */
			if (packet[0] > 2)
				break;
			at += size < 4 ? 4 : size;
			continue;
		}
		if (size < 6 || !copy(f, at, size, packet))
			break;
		at += size;
		count = (int)rd16(packet + 4);
		from = 6 + 2 * (size_t)count;
		if (count != c->n || from > size)
			break;
		ready = (size_t)-1;
		for (i = 0; i < count; i++)
		{
			Stream *s = &c->s[i];
			const size_t n = rd16(packet + 6 + 2 * i);
			if (n > size - from)
			{
				err = MESH_ERR_BITSTREAM;
				break;
			}
			if (s->role != NONE && s->bits)
			{
				if (n > s->room - s->have)
				{
					const size_t room = (s->have + n) * 2 + 64;
					u8 *q = realloc(s->q, room);
					if (!q)
					{
						err = MESH_ERR_MEMORY;
						break;
					}
					s->q = q;
					s->room = room;
				}
				memcpy(s->q + s->have, packet + from, n);
				s->have += n;
				if ((s->have * 8 - s->bit) / (size_t)s->bits < ready)
					ready = (s->have * 8 - s->bit) / (size_t)s->bits;
			}
			from += n;
		}
		if (err != MESH_OK)
			break;
		if (ready > left)
			ready = (size_t)left;
		check_colors(c, ready);
		err = add_records(cloud, c, ready);
		left -= ready;
		for (i = 0; i < c->n; i++)
		{
			Stream *s = &c->s[i];
			if (s->role != NONE && s->bits)
			{
				const size_t bit = s->bit + ready * (size_t)s->bits;
				s->have -= bit / 8;
				memmove(s->q, s->q + bit / 8, s->have);
				s->bit = bit % 8;
			}
		}
	}
	free(packet);
	/* cut short: what is there is drawn */
	return err == MESH_ERR_BITSTREAM && cloud->m->nv ? MESH_OK : err;
}

/* What an element says about the scan it is in. */
static void read_element(Scan *c, const Text *path, int depth, const Tag *g)
{
	static const char *const axes[4] = {"w", "x", "y", "z"};
	static const char *const limits[4][2] = {{"colorRedMinimum", "colorRedMaximum"}, {"colorGreenMinimum", "colorGreenMaximum"}, {"colorBlueMinimum", "colorBlueMaximum"}, {"intensityMinimum", "intensityMaximum"}};
	const double v = g->kind == TAG_ALONE ? 0 : real(g->value, 0);
	int i, j;
	/* path[0] is what is inside of the scan: an empty element means zero */
	if (depth == 3 && is(path[0], "pose"))
	{
		for (i = 0; i < 4; i++)
			if (is(path[2], axes[i]) && fabs(v) < 1e12)
			{
				if (is(path[1], "rotation"))
					c->turn[i] = v;
				else if (i && is(path[1], "translation"))
					c->shift[i - 1] = v;
			}
	}
	else if (depth == 2 && (is(path[0], "colorLimits") || is(path[0], "intensityLimits")))
	{
		for (i = 0; i < 4; i++)
			for (j = 0; j < 2; j++)
				if (is(path[1], limits[i][j]))
				{
					double k = v;
					if (is(attribute(g, "type"), "ScaledInteger"))
						k = v * real(attribute(g, "scale"), 1) + real(attribute(g, "offset"), 0);
					c->limits[i][j] = k;
				}
	}
}

/* Goes through the scans of the XML; without a cloud, only counts the points. */
static int each_scan(const File *f, Text xml, Cloud *cloud, u64 *count)
{
	Text path[MAX_DEPTH];
	Scan *c = malloc(sizeof(Scan));
	int depth = 0, inside = 0, err = MESH_OK, bad = MESH_OK;
	if (!c)
		return MESH_ERR_MEMORY;
	scan_start(c);
	while (err == MESH_OK)
	{
		Tag g = next_tag(&xml);
		if (g.kind == TAG_END)
			break;
		if (g.kind == TAG_CLOSE)
		{
			if (depth)
				depth--;
			if (inside && depth == 2)
			{
				if (c->count && cloud && !c->too_many)
				{
					/* a rotation is of length one */
					double l = sqrt(c->turn[0] * c->turn[0] + c->turn[1] * c->turn[1] + c->turn[2] * c->turn[2] + c->turn[3] * c->turn[3]);
					int i;
					for (i = 0; i < 4; i++)
						c->turn[i] = l > 1e-9 ? c->turn[i] / l : !i;
					err = read_points(f, cloud, c);
					if (err != MESH_ERR_MEMORY)
					{
						/* a damaged scan does not hide the others */
						if (err != MESH_OK)
							bad = err;
						err = MESH_OK;
					}
				}
				if (count)
					*count += c->count;
				scan_free(c);
				scan_start(c);
				inside = 0;
			}
			continue;
		}
		if (depth == MAX_DEPTH)
		{
			err = MESH_ERR_BITSTREAM;
			break;
		}
		path[depth] = g.name;
		if (depth == 2 && is(path[1], "data3D") && g.kind == TAG_OPEN)
			inside = 1;
		else if (inside && depth > 2)
		{
			read_element(c, path + 3, depth - 2, &g);
			if (depth == 3 && is(g.name, "points"))
			{
				c->at = (u64)whole(attribute(&g, "fileOffset"), 0);
				c->count = (u64)whole(attribute(&g, "recordCount"), 0);
				if (c->count > f->length * 8)
					c->count = f->length * 8;
			}
			else if (depth > 4 && is(path[3], "points") && is(path[4], "prototype"))
			{
				const Text type = attribute(&g, "type");
				if (!is(type, "Structure") && !is(type, "Vector"))
					add_stream(c, &g, type);
			}
		}
		if (g.kind == TAG_OPEN)
			depth++;
	}
	scan_free(c);
	free(c);
	return err != MESH_OK ? err : cloud && !cloud->m->nv ? bad : MESH_OK;
}

static int by_value(const void *a, const void *b)
{
	const float p = *(const float *)a, q = *(const float *)b;
	return p < q ? -1 : p > q;
}

/* The scans without colours are in greys, by how much light came back: from the
 * 2 % weakest to the 2 % strongest. */
static int color_by_glow(Mesh *m)
{
	const size_t step = m->nv / 100000 + 1;
	float *g = malloc((m->nv / step + 1) * sizeof(float));
	double lo, hi;
	size_t i, n = 0;
	if (!g)
		return MESH_ERR_MEMORY;
	for (i = 0; i < m->nv; i += step)
		if (m->v[i].n[1] > 0)
			g[n++] = m->v[i].n[0];
	if (n)
	{
		qsort(g, n, sizeof(float), by_value);
		lo = g[n / 50];
		hi = g[n - 1 - n / 50];
		for (i = 0; i < m->nv; i++)
			if (m->v[i].n[1] > 0)
			{
				double t = hi > lo ? (m->v[i].n[0] - lo) / (hi - lo) : 0.5;
				t = t < 0 ? 0 : t > 1 ? 1 : t;
				/* none black: the background is dark in a canvas */
				m->v[i].c[0] = m->v[i].c[1] = m->v[i].c[2] = (u8)(40 + 205 * t + 0.5);
			}
	}
	free(g);
	return MESH_OK;
}

int mesh_load_e57(Mesh *m, const unsigned char *data, size_t size)
{
	File f;
	Cloud c;
	Text xml;
	char *text;
	u64 at, length, count = 0;
	size_t i;
	int err;

	if (size < 48 || memcmp(data, "ASTM-E57", 8))
		return MESH_ERR_BITSTREAM;
	if (rd32(data + 8) != 1)
		return MESH_ERR_VARIANT;
	f.data = data;
	f.size = size;
	f.page = rd64(data + 40);
	if (f.page < 64 || f.page > 1u << 24)
		return MESH_ERR_BITSTREAM;
	f.length = without_checksums(&f, size);
	at = without_checksums(&f, rd64(data + 24));
	length = rd64(data + 32);
	if (at > f.length || length > f.length - at || !length)
		return MESH_ERR_BITSTREAM;
	if (length > MAX_XML)
		return MESH_ERR_VARIANT;
	text = malloc((size_t)length);
	if (!text)
		return MESH_ERR_MEMORY;
	if (!copy(&f, at, (size_t)length, (u8 *)text))
	{
		free(text);
		return MESH_ERR_BITSTREAM;
	}
	xml.p = text;
	xml.end = text + length;

	memset(&c, 0, sizeof(c));
	c.m = m;
	err = each_scan(&f, xml, NULL, &count);
	if (err == MESH_OK && count)
	{
		c.every = (count + MAX_POINTS - 1) / MAX_POINTS;
		err = each_scan(&f, xml, &c, NULL);
	}
	free(text);
	if (err != MESH_OK)
		return err;
	if (!m->nv)
		return MESH_ERR_EMPTY;
	m->z_up = 1;
	m->colored = 1;
	if (c.glows)
		err = color_by_glow(m);
	else if (!c.colors)
		err = mesh_color_by_height(m);
	for (i = 0; i < m->nv; i++)
		m->v[i].n[0] = m->v[i].n[1] = 0;
	return err;
}
