/*
 *  3MF: a ZIP package holding the models as XML - see mesh3d.h. Reads the core
 *  specification, the colours and textures of the materials extension, and the
 *  objects the production extension puts in other parts of the package.
 *  Beam lattices, slices and composite materials are not drawn.
 */

#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

/* ------------------------------------------------------------------------- */
/* The package                                                               */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const char *name;    /* not terminated */
	size_t len;
	double csize, usize, offset;
	unsigned int method, flags;
} ZipEntry;

typedef struct
{
	const unsigned char *data;
	size_t size;
	ZipEntry *e;
	size_t n, cap;
} Zip;

static unsigned int u16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static double u32(const unsigned char *p) { return u16(p) + 65536.0 * u16(p + 2); }
static double u64(const unsigned char *p) { return u32(p) + 4294967296.0 * u32(p + 4); }

static int zip_open(Zip *z, const unsigned char *data, size_t size)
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
static const ZipEntry *zip_find(const Zip *z, const char *name, size_t len)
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

static int zip_read(const Zip *z, const ZipEntry *e, unsigned char **out, size_t *size)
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

/* ------------------------------------------------------------------------- */
/* Its XML                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const char *p, *end;
	const char *name, *attrs, *attrs_end;
	size_t len;
	int closing;
} Xml;

/* The next tag; name without its namespace prefix. */
static int xml_next(Xml *x)
{
	for (;;)
	{
		const char *s = memchr(x->p, '<', (size_t)(x->end - x->p)), *q;
		char quote = 0;
		if (!s || ++s >= x->end)
			return 0;
		if (x->end - s >= 3 && memcmp(s, "!--", 3) == 0)
		{
			for (q = s + 3; x->end - q >= 3 && memcmp(q, "-->", 3) != 0; q++)
				;
			if (x->end - q < 3)
				return 0;
			x->p = q + 3;
			continue;
		}
		for (q = s; q < x->end && (quote || *q != '>'); q++)
		{
			if (quote)
			{
				if (*q == quote)
					quote = 0;
			}
			else if (*q == '"' || *q == '\'')
				quote = *q;
		}
		if (q >= x->end)
			return 0;
		x->p = q + 1;
		if (*s == '?' || *s == '!')
			continue;
		x->closing = *s == '/';
		if (x->closing)
			s++;
		x->name = s;
		for (; s < q && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' && *s != '/'; s++)
			if (*s == ':')
				x->name = s + 1;
		x->len = (size_t)(s - x->name);
		x->attrs = s;
		x->attrs_end = q;
		return 1;
	}
}

static int is(const Xml *x, const char *name) { return x->len == strlen(name) && memcmp(x->name, name, x->len) == 0; }

static const char *attr(const Xml *x, const char *name, size_t *len)
{
	const char *s = x->attrs, *n, *v;
	size_t want = strlen(name), have;
	while (s < x->attrs_end)
	{
		char quote;
		while (s < x->attrs_end && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n' || *s == '/'))
			s++;
		n = s;
		while (s < x->attrs_end && *s != '=' && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n')
		{
			if (*s == ':')
				n = s + 1;
			s++;
		}
		have = (size_t)(s - n);
		while (s < x->attrs_end && *s != '"' && *s != '\'')
			s++;
		if (s >= x->attrs_end)
			return NULL;
		quote = *s++;
		v = s;
		while (s < x->attrs_end && *s != quote)
			s++;
		if (have == want && memcmp(n, name, want) == 0)
		{
			*len = (size_t)(s - v);
			return v;
		}
		s++;
	}
	return NULL;
}

static int attr_number(const Xml *x, const char *name, double *v)
{
	size_t n;
	const char *s = attr(x, name, &n);
	return s && mesh_number(&s, s + n, v);
}

/* A non-negative integer, or -1. */
static long attr_int(const Xml *x, const char *name)
{
	double v;
	return attr_number(x, name, &v) && v >= 0 && v < 2147483647.0 ? (long)v : -1;
}

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1; }

/* #RRGGBB or #RRGGBBAA */
static void attr_color(const Xml *x, const char *name, unsigned char *c)
{
	size_t n, i;
	const char *s = attr(x, name, &n);
	memset(c, 255, 4);
	if (!s || (n != 7 && n != 9) || *s != '#')
		return;
	for (i = 0; i + 1 < n; i += 2)
	{
		int a = hex(s[1 + i]), b = hex(s[2 + i]);
		if (a >= 0 && b >= 0)
			c[i / 2] = (unsigned char)(a * 16 + b);
	}
}

/* ------------------------------------------------------------------------- */
/* The models                                                                */
/* ------------------------------------------------------------------------- */

typedef struct
{
	const char *path;    /* in the XML that names it, or in the package */
	size_t len;
	unsigned char *xml;
} Part;

typedef enum { RES_COLORS, RES_UVS, RES_TEXTURE, RES_OTHER } ResourceType;

typedef struct
{
	size_t part;
	long id;
	ResourceType type;
	size_t first, n;     /* in colors or uvs */
	long texid;
	const char *path;    /* of a picture */
	size_t len;
	MeshWrap wrap[2];
	int mat;             /* its material once made, or -1 */
} Resource;

typedef struct
{
	size_t part;
	long id, pid, pindex;
	size_t v, nv, t, nt, c, nc;
} Object;

typedef struct { float p[3]; } Point;
typedef struct { unsigned int v[3]; long pid, p[3]; } Facet;
typedef struct { unsigned char c[4]; } Color;
typedef struct { float t[2]; } Uv;

typedef struct
{
	size_t part;         /* where the object is */
	long id;
	float m[12];
} Use;

typedef struct
{
	Zip zip;
	Part *part;          size_t nparts, cparts;
	Resource *res;       size_t nres, cres;
	Object *obj;         size_t nobj, cobj;
	Point *pt;           size_t npt, cpt;
	Facet *fc;           size_t nfc, cfc;
	Color *col;          size_t ncol, ccol;
	Uv *uv;              size_t nuv, cuv;
	Use *use;            size_t nuse, cuse;      /* components */
	Use *item;           size_t nitem, citem;
	size_t budget;       /* objects that may still be drawn */
	Mesh *mesh;
} Model;

#define GROW(array, cap, n) mesh_grow((void **)&(array), &(cap), (n), 1, sizeof(*(array)))

static int part_index(Model *m, const char *path, size_t len, size_t *index)
{
	const ZipEntry *e = zip_find(&m->zip, path, len);
	size_t i;
	int err;
	if (!e)
		return MESH_ERR_BITSTREAM;
	for (i = 0; i < m->nparts; i++)
		if (m->part[i].path == e->name)
		{
			*index = i;
			return MESH_OK;
		}
	err = GROW(m->part, m->cparts, m->nparts);
	if (err != MESH_OK)
		return err;
	m->part[m->nparts].path = e->name;
	m->part[m->nparts].len = e->len;
	m->part[m->nparts].xml = NULL;
	*index = m->nparts++;
	return MESH_OK;
}

static int read_use(Model *m, const Xml *x, size_t part, Use *u)
{
	static const float identity[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
	size_t n;
	const char *s = attr(x, "path", &n), *end;
	double v;
	int i, err;
	u->part = part;
	u->id = attr_int(x, "objectid");
	if (s)
	{
		err = part_index(m, s, n, &u->part);
		if (err != MESH_OK)
			return err;
	}
	memcpy(u->m, identity, sizeof(identity));
	s = attr(x, "transform", &n);
	if (s)
		for (i = 0, end = s + n; i < 12; i++)
		{
			if (!mesh_number(&s, end, &v))
				return MESH_ERR_BITSTREAM;
			u->m[i] = (float)v;
		}
	return MESH_OK;
}

static MeshWrap tile_style(const Xml *x, const char *name)
{
	size_t n;
	const char *s = attr(x, name, &n);
	return !s || n < 5 ? MESH_REPEAT : memcmp(s, "mirro", 5) == 0 ? MESH_MIRROR : memcmp(s, "clamp", 5) == 0 ? MESH_CLAMP : MESH_REPEAT;
}

static int read_part(Model *m, size_t part)
{
	const ZipEntry *e = zip_find(&m->zip, m->part[part].path, m->part[part].len);
	Xml x;
	size_t size = 0;
	Object *o = NULL;
	Resource *r = NULL;
	int err = e ? zip_read(&m->zip, e, &m->part[part].xml, &size) : MESH_ERR_BITSTREAM;
	if (err != MESH_OK)
		return err;
	x.p = (const char *)m->part[part].xml;
	x.end = x.p + size;
	if (size >= 2 && ((unsigned char)x.p[0] >= 0xFE && (unsigned char)x.p[1] >= 0xFE))
		return MESH_ERR_VARIANT;  /* UTF-16 */
	while (err == MESH_OK && xml_next(&x))
	{
		double v[3];
		int k;
		if (x.closing)
		{
			if (is(&x, "object"))
				o = NULL;
			continue;
		}
		if (is(&x, "vertex") && o)
		{
			if (!attr_number(&x, "x", &v[0]) || !attr_number(&x, "y", &v[1]) || !attr_number(&x, "z", &v[2]))
				return MESH_ERR_BITSTREAM;
			err = GROW(m->pt, m->cpt, m->npt);
			if (err != MESH_OK)
				break;
			for (k = 0; k < 3; k++)
				m->pt[m->npt].p[k] = (float)v[k];
			m->npt++;
			o->nv++;
		}
		else if (is(&x, "triangle") && o)
		{
			static const char *const vs[3] = {"v1", "v2", "v3"}, *const ps[3] = {"p1", "p2", "p3"};
			Facet *f;
			err = GROW(m->fc, m->cfc, m->nfc);
			if (err != MESH_OK)
				break;
			f = &m->fc[m->nfc];
			for (k = 0; k < 3; k++)
			{
				long i = attr_int(&x, vs[k]);
				if (i < 0)
					return MESH_ERR_BITSTREAM;
				f->v[k] = (unsigned int)i;
				f->p[k] = attr_int(&x, ps[k]);
			}
			f->pid = attr_int(&x, "pid");
			/* p1 alone goes for the three corners, none for the object's */
			if (f->p[0] < 0)
			{
				f->pid = o->pid;
				f->p[0] = o->pindex;
				f->p[1] = f->p[2] = -1;
			}
			else if (f->pid < 0)
				f->pid = o->pid;
			if (f->p[1] < 0 || f->p[2] < 0)
				f->p[1] = f->p[2] = f->p[0];
			m->nfc++;
			o->nt++;
		}
		else if (is(&x, "object"))
		{
			err = GROW(m->obj, m->cobj, m->nobj);
			if (err != MESH_OK)
				break;
			o = &m->obj[m->nobj++];
			memset(o, 0, sizeof(*o));
			o->part = part;
			o->id = attr_int(&x, "id");
			o->pid = attr_int(&x, "pid");
			o->pindex = attr_int(&x, "pindex");
			o->v = m->npt;
			o->t = m->nfc;
			o->c = m->nuse;
			r = NULL;
		}
		else if (is(&x, "component") && o)
		{
			err = GROW(m->use, m->cuse, m->nuse);
			if (err == MESH_OK)
				err = read_use(m, &x, part, &m->use[m->nuse]);
			if (err == MESH_OK)
			{
				m->nuse++;
				o->nc++;
			}
		}
		else if (is(&x, "item"))
		{
			/* only the first model of the package has a build that counts */
			if (part)
				continue;
			err = GROW(m->item, m->citem, m->nitem);
			if (err == MESH_OK)
				err = read_use(m, &x, part, &m->item[m->nitem]);
			if (err == MESH_OK)
				m->nitem++;
		}
		else if (is(&x, "basematerials") || is(&x, "colorgroup") || is(&x, "texture2dgroup") || is(&x, "texture2d")
		         || is(&x, "compositematerials") || is(&x, "multiproperties"))
		{
			err = GROW(m->res, m->cres, m->nres);
			if (err != MESH_OK)
				break;
			r = &m->res[m->nres++];
			memset(r, 0, sizeof(*r));
			r->part = part;
			r->id = attr_int(&x, "id");
			r->texid = attr_int(&x, "texid");
			r->mat = -1;
			r->type = is(&x, "basematerials") || is(&x, "colorgroup") ? RES_COLORS : is(&x, "texture2dgroup") ? RES_UVS
			        : is(&x, "texture2d") ? RES_TEXTURE : RES_OTHER;
			r->first = r->type == RES_COLORS ? m->ncol : m->nuv;
			if (r->type == RES_TEXTURE)
			{
				r->path = attr(&x, "path", &r->len);
				r->wrap[0] = tile_style(&x, "tilestyleu");
				r->wrap[1] = tile_style(&x, "tilestylev");
			}
		}
		else if ((is(&x, "base") || is(&x, "color")) && r && r->type == RES_COLORS)
		{
			err = GROW(m->col, m->ccol, m->ncol);
			if (err != MESH_OK)
				break;
			attr_color(&x, is(&x, "base") ? "displaycolor" : "color", m->col[m->ncol++].c);
			r->n++;
		}
		else if (is(&x, "tex2coord") && r && r->type == RES_UVS)
		{
			if (!attr_number(&x, "u", &v[0]) || !attr_number(&x, "v", &v[1]))
				return MESH_ERR_BITSTREAM;
			err = GROW(m->uv, m->cuv, m->nuv);
			if (err != MESH_OK)
				break;
			m->uv[m->nuv].t[0] = (float)v[0];
			m->uv[m->nuv++].t[1] = (float)(1 - v[1]);  /* v goes up in 3MF */
			r->n++;
		}
	}
	return err;
}

static Resource *resource(Model *m, size_t part, long id)
{
	size_t i;
	for (i = 0; id >= 0 && i < m->nres; i++)
		if (m->res[i].id == id && m->res[i].part == part)
			return &m->res[i];
	return NULL;
}

/* The material that draws the picture of a texture group; 0, the default one,
 * without a usable picture. */
static int texture_material(Model *m, Resource *g, unsigned int *mat)
{
	Resource *t;
	int err = MESH_OK, index = -1;
	if (g->mat < 0)
	{
		g->mat = 0;
		t = resource(m, g->part, g->texid);
		if (t && t->type == RES_TEXTURE && t->path)
		{
			const ZipEntry *e = zip_find(&m->zip, t->path, t->len);
			unsigned char *data;
			size_t size;
			if (e && zip_read(&m->zip, e, &data, &size) == MESH_OK)
			{
				err = mesh_add_picture(m->mesh, data, size, &index);
				free(data);
			}
		}
		if (err == MESH_OK && index >= 0)
			err = GROW(m->mesh->mat, m->mesh->cmat, m->mesh->nmat);
		if (err != MESH_OK)
			return err;
		if (index >= 0)
		{
			MeshMaterial *q = &m->mesh->mat[m->mesh->nmat];
			mesh_material_default(q);
			q->tex = index;
			memcpy(q->wrap, t->wrap, sizeof(q->wrap));
			g->mat = (int)m->mesh->nmat++;
		}
	}
	*mat = (unsigned int)g->mat;
	return err;
}

/* a then b, both as rows of 3 of a 4 x 3 matrix that multiplies row vectors */
static void chain(float *r, const float *a, const float *b)
{
	int i, j;
	for (i = 0; i < 4; i++)
		for (j = 0; j < 3; j++)
			r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j] + (i == 3 ? b[9 + j] : 0);
}

static int draw(Model *m, const Use *u, const float *transform, int depth)
{
	const Object *o = NULL;
	Mesh *mesh = m->mesh;
	MeshVertex *v;
	size_t base, i;
	float t[12];
	int err, k, j;

	for (i = 0; i < m->nobj && !o; i++)
		if (m->obj[i].id == u->id && m->obj[i].part == u->part)
			o = &m->obj[i];
	/* components that go round in circles, or multiply without end */
	if (!o || depth > 32 || !m->budget)
		return MESH_ERR_BITSTREAM;
	m->budget--;
	if (transform)
		chain(t, u->m, transform);
	else
		memcpy(t, u->m, sizeof(t));
	for (i = 0; i < o->nc; i++)
	{
		err = draw(m, &m->use[o->c + i], t, depth + 1);
		if (err != MESH_OK)
			return err;
	}
	if (!o->nt)
		return MESH_OK;
	base = mesh->nv;
	err = mesh_add_vertices(mesh, o->nv, &v);
	if (err != MESH_OK)
		return err;
	for (i = 0; i < o->nv; i++)
		for (j = 0; j < 3; j++)
		{
			const float *p = m->pt[o->v + i].p;
			v[i].p[j] = p[0] * t[j] + p[1] * t[3 + j] + p[2] * t[6 + j] + t[9 + j];
		}
	for (i = 0; i < o->nt; i++)
	{
		const Facet *f = &m->fc[o->t + i];
		Resource *r = resource(m, o->part, f->pid);
		size_t at[3];
		unsigned int mat = 0;
		for (k = 0; k < 3; k++)
		{
			if (f->v[k] >= o->nv)
				return MESH_ERR_BITSTREAM;
			at[k] = base + f->v[k];
		}
		if (r && r->type == RES_UVS)
		{
			err = texture_material(m, r, &mat);
			if (err != MESH_OK)
				return err;
			if (!mat)
				r = NULL;
		}
		if (r && (r->type == RES_COLORS || r->type == RES_UVS) && f->p[0] >= 0 && (size_t)f->p[0] < r->n
		    && (size_t)f->p[1] < r->n && (size_t)f->p[2] < r->n)
		{
			/* properties go by triangle: its corners are vertices of its own */
			err = mesh_add_vertices(mesh, 3, &v);
			if (err != MESH_OK)
				return err;
			for (k = 0; k < 3; k++)
			{
				memcpy(v[k].p, mesh->v[at[k]].p, sizeof(v[k].p));
				if (r->type == RES_COLORS)
					memcpy(v[k].c, m->col[r->first + (size_t)f->p[k]].c, 4);
				else
					memcpy(v[k].t, m->uv[r->first + (size_t)f->p[k]].t, sizeof(v[k].t));
				at[k] = mesh->nv - 3 + (size_t)k;
			}
			mesh->colored = 1;
		}
		else
			mat = 0;
		err = mesh_add_triangle(mesh, at[0], at[1], at[2], mat);
		if (err != MESH_OK)
			return err;
	}
	return MESH_OK;
}

static int first_model(Model *m, size_t *part)
{
	static const char rels[] = "_rels/.rels", usual[] = "3D/3dmodel.model";
	const ZipEntry *e = zip_find(&m->zip, rels, sizeof(rels) - 1);
	unsigned char *xml;
	size_t size, n;
	int err = MESH_ERR_BITSTREAM;
	if (e && zip_read(&m->zip, e, &xml, &size) == MESH_OK)
	{
		Xml x;
		x.p = (const char *)xml;
		x.end = x.p + size;
		while (err != MESH_OK && xml_next(&x))
		{
			const char *type = is(&x, "Relationship") ? attr(&x, "Type", &n) : NULL;
			if (!type || n < 8 || memcmp(type + n - 8, "/3dmodel", 8) != 0)
				continue;
			type = attr(&x, "Target", &n);
			if (type)
				err = part_index(m, type, n, part);
		}
		free(xml);
	}
	return err == MESH_OK ? err : part_index(m, usual, sizeof(usual) - 1, part);
}

int mesh_load_3mf(Mesh *mesh, const unsigned char *data, size_t size)
{
	Model m;
	size_t i;
	int err;

	memset(&m, 0, sizeof(m));
	m.mesh = mesh;
	m.budget = 100000;
	mesh->z_up = 1;
	err = zip_open(&m.zip, data, size);
	if (err == MESH_OK)
		err = first_model(&m, &i);
	/* the parts it names are added to the list as they are met */
	for (i = 0; i < m.nparts && err == MESH_OK; i++)
		err = read_part(&m, i);
	for (i = 0; i < m.nitem && err == MESH_OK; i++)
		err = draw(&m, &m.item[i], NULL, 0);
	if (err == MESH_OK && !mesh->nt)
		err = MESH_ERR_EMPTY;
	for (i = 0; i < m.nparts; i++)
		free(m.part[i].xml);
	free(m.zip.e);
	free(m.part);
	free(m.res);
	free(m.obj);
	free(m.pt);
	free(m.fc);
	free(m.col);
	free(m.uv);
	free(m.use);
	free(m.item);
	return err;
}
