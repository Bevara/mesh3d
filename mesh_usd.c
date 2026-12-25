/*
 *  USD scenes: USDZ packages, and single .usdc and .usda files - see mesh3d.h.
 *  The files are read by usd_layer.c; here the scene is composed (sublayers,
 *  references, payloads, inherits, variants), and its meshes, simple shapes and
 *  instances are flattened into one Mesh as they are at the first time sample,
 *  skeletons included. Subdivision surfaces are drawn as their cage, with smooth
 *  normals; curves, NURBS, blend shapes and MaterialX are not drawn.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"
#include "mesh_zip.h"
#include "usd_layer.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MAX_DEPTH 100        /* of the prims */
#define MAX_ARCS 24          /* references through references */
#define MAX_PRIMS 2000000
#define MAX_VERTICES 24e6

/* How the paths of a layer are written in the scene. */
typedef struct Map
{
	const char *from, *to;
	const struct Map *rest;  /* for the paths outside of from, in the same layer */
} Map;

/* Something said of a prim; the strongest comes first. */
typedef struct
{
	UsdLayer *layer;
	UsdLayer *stack;         /* the layer whose sublayers it is one of */
	const UsdNode *node;
	const Map *map;
	unsigned int site;       /* the same for the layers read together */
} Op;

typedef struct
{
	Op *op;
	size_t n, cap;
} Ops;

typedef struct Look
{
	const char *path;
	unsigned int mat;
	const char *st;          /* the texture coordinates it reads */
	int vertex_color;
	struct Look *next;
} Look;

typedef struct Picture
{
	const ZipEntry *entry;
	int index;
	struct Picture *next;
} Picture;

typedef struct
{
	Mesh *m;
	UsdArena mem;            /* what is read, given back after each prim */
	UsdArena keep;           /* the layers, the looks and the pictures */
	Zip zip;
	UsdLayer *layers;
	Look *looks;
	Picture *pictures;
	size_t prims;
	Ops implied;             /* what the scene says of the classes of what it references */
	unsigned int sites;
	int external, points, instances;
	int broken;              /* something of the scene was not read */
} Usd;

typedef struct
{
	double m[16];            /* rows, for vectors written as rows: p' = p m */
	const char *material;
	int strong;              /* the material wins over those below */
	const char *skeleton;
	const double *color;
} State;

/* ------------------------------------------------------------------------- */
/* Layers                                                                    */
/* ------------------------------------------------------------------------- */

static UsdLayer *root_layer(const Usd *u)
{
	UsdLayer *l = u->layers;
	while (l && l->next)
		l = l->next;
	return l;
}

static UsdLayer *add_layer(Usd *u, const char *name, unsigned char *data, size_t size)
{
	UsdLayer *l = usd_alloc(&u->keep, 1, sizeof(UsdLayer));
	int err;
	if (!l)
	{
		free(data);
		u->mem.err = MESH_ERR_MEMORY;
		return NULL;
	}
	l->arena = &u->keep;
	l->name = name;
	l->data = data;
	l->size = size;
	l->next = u->layers;
	u->layers = l;
	err = usd_open_layer(l);
	l->arena = &u->mem;
	if (err == MESH_OK)
		return l;
	/* (an arena stays in error once it is) */
	u->broken = 1;
	if (err == MESH_ERR_MEMORY || !l->next)
		u->mem.err = err;
	else
		u->keep.err = MESH_OK;
	l->root = NULL;
	return NULL;
}

/* The entry that a layer names, from the place where it is itself. */
static const ZipEntry *find_file(Usd *u, const UsdLayer *from, const char *name)
{
	const size_t dir = strrchr(from->name, '/') && name[0] != '/' ? (size_t)(strrchr(from->name, '/') - from->name) + 1 : 0, len = strlen(name);
	char *path = usd_alloc(&u->mem, dir + len + 1, 1);
	const ZipEntry *e;
	size_t i, o = 0;
	if (!path)
		return NULL;
	memcpy(path, from->name, dir);
	memcpy(path + dir, name, len);
	/* "./" and "../" */
	for (i = 0; i < dir + len;)
	{
		size_t n = 0;
		while (i + n < dir + len && path[i + n] != '/')
			n++;
		if (n == 2 && path[i] == '.' && path[i + 1] == '.')
		{
			if (o)
				o--;
			while (o && path[o - 1] != '/')
				o--;
		}
		else if (n && !(n == 1 && path[i] == '.'))
		{
			memmove(path + o, path + i, n);
			o += n;
			if (i + n < dir + len)
				path[o++] = '/';
		}
		i += n + 1;
	}
	e = u->zip.n ? mesh_zip_find(&u->zip, path, o) : NULL;
	/* (some packages name their files from their root) */
	if (!e && u->zip.n)
		e = mesh_zip_find(&u->zip, name, len);
	if (!e)
		u->external = 1;
	return e;
}

static UsdLayer *open_file(Usd *u, const UsdLayer *from, const char *name)
{
	const ZipEntry *e = find_file(u, from, name);
	UsdLayer *l;
	unsigned char *data;
	char *own;
	size_t size;
	int err;
	if (!e)
		return NULL;
	for (l = u->layers; l; l = l->next)
		if (strlen(l->name) == e->len && memcmp(l->name, e->name, e->len) == 0)
			return l->root ? l : NULL;
	own = usd_alloc(&u->keep, e->len + 1, 1);
	if (!own)
		return NULL;
	memcpy(own, e->name, e->len);
	err = mesh_zip_read(&u->zip, e, &data, &size);
	if (err != MESH_OK)
	{
		u->broken = 1;
		if (err == MESH_ERR_MEMORY)
			u->mem.err = err;
		return NULL;
	}
	return add_layer(u, own, data, size);
}

/* ------------------------------------------------------------------------- */
/* Composition                                                               */
/* ------------------------------------------------------------------------- */

/* A path of a layer, in the scene. */
static const char *map_path(Usd *u, const Map *map, const char *path)
{
	for (; map; map = map->rest)
	{
		const size_t n = strcmp(map->from, "/") == 0 ? 0 : strlen(map->from);
		const size_t to = strcmp(map->to, "/") == 0 ? 0 : strlen(map->to);
		char *r;
		if (strncmp(path, map->from, n) != 0 || (path[n] && path[n] != '/' && path[n] != '.'))
			continue;
		if (n == to && memcmp(map->from, map->to, n) == 0)
			return path;
		r = usd_alloc(&u->mem, to + strlen(path + n) + 1, 1);
		if (!r)
			return NULL;
		memcpy(r, map->to, to);
		strcpy(r + to, path + n);
		return r;
	}
	return NULL;
}

/* The next name of a path at *p, and what kind it is; 0 at the end. */
static int path_step(Usd *u, const char **p, UsdNodeKind *kind, const char **name)
{
	const char *s = *p, *e;
	char *r;
	while (*s == '/')
		s++;
	if (!*s)
		return 0;
	*kind = USD_PRIM;
	if (*s == '{')
	{
		*kind = USD_VARIANT;
		for (e = s; *e && *e != '}'; e++)
			;
		if (*e)
			e++;
	}
	else
	{
		if (*s == '.')
		{
			*kind = USD_PROPERTY;
			s++;
		}
		for (e = s; *e && *e != '/' && *e != '{' && (*kind == USD_PROPERTY || *e != '.'); e++)
			;
	}
	r = usd_alloc(&u->mem, (size_t)(e - s) + 1, 1);
	if (!r || e == s)
		return 0;
	memcpy(r, s, (size_t)(e - s));
	*name = r;
	*p = e;
	return 1;
}

static const UsdNode *find_node(Usd *u, const UsdLayer *l, const char *path)
{
	const UsdNode *n = l->root;
	UsdNodeKind kind;
	const char *name;
	while (n && path_step(u, &path, &kind, &name))
		n = usd_child(n, kind, name);
	return n;
}

static int push(Usd *u, Ops *o, UsdLayer *l, UsdLayer *stack, const UsdNode *n, const Map *map, unsigned int site)
{
	if (o->n == o->cap)
	{
		Op *p = usd_alloc(&u->mem, o->cap ? o->cap * 2 : 4, sizeof(Op));
		if (!p)
			return 0;
		if (o->n)
			memcpy(p, o->op, o->n * sizeof(Op));
		o->op = p;
		o->cap = o->cap ? o->cap * 2 : 4;
	}
	o->op[o->n].layer = l;
	o->op[o->n].stack = stack;
	o->op[o->n].node = n;
	o->op[o->n].map = map;
	o->op[o->n++].site = site;
	return 1;
}

static void add_arcs(Usd *u, Ops *o, size_t from, size_t to, const char *path, int depth);

/* What a layer and its sublayers say at a path. */
static void add_layers(Usd *u, Ops *o, UsdLayer *l, UsdLayer *stack, const char *path, const Map *map, unsigned int site, int depth)
{
	const UsdNode *n = find_node(u, l, path);
	UsdValue sub;
	size_t i;
	if (n && n->has_spec && !push(u, o, l, stack, n, map, site))
		return;
	if (depth > MAX_ARCS)
		return;
	sub = usd_field(l, l->root, "subLayers");
	for (i = 0; sub.kind == USD_ITEMS && i < sub.count; i++)
	{
		UsdLayer *s = open_file(u, l, sub.item[i].s);
		if (s && s != l)
			add_layers(u, o, s, stack, path, map, site, depth + 1);
	}
}

static void add_site(Usd *u, Ops *o, UsdLayer *l, const char *from, const char *path, const Map *rest, int depth)
{
	const size_t first = o->n;
	Map *map = usd_alloc(&u->mem, 1, sizeof(Map));
	size_t i;
	if (!map)
		return;
	map->from = from;
	map->to = path;
	map->rest = rest;
	add_layers(u, o, l, l, from, map, ++u->sites, 0);
	/* the same place again is a circle */
	for (i = 0; i < first && o->n > first; i++)
		if (o->op[i].node == o->op[first].node)
		{
			o->n = first;
			return;
		}
	add_arcs(u, o, first, o->n, path, depth + 1);
}

static const char *default_prim(Usd *u, UsdLayer *l)
{
	const UsdValue v = usd_field(l, l->root, "defaultPrim");
	char *r;
	if (v.kind != USD_ITEMS || !v.count || !v.item[0].s[0])
		return NULL;
	r = usd_alloc(&u->mem, strlen(v.item[0].s) + 2, 1);
	if (!r)
		return NULL;
	strcpy(r + 1, v.item[0].s);
	if (r[1] == '/')
		return r + 1;
	r[0] = '/';
	return r;
}

/* The selection of a variant set: by the strongest opinion. */
static const char *selection(const Ops *o, const char *set, size_t n)
{
	size_t i, k;
	for (i = 0; i < o->n; i++)
	{
		const UsdValue v = usd_field(o->op[i].layer, o->op[i].node, "variantSelection");
		for (k = 0; v.kind == USD_ITEMS && k < v.count; k++)
			if (strlen(v.item[k].s) == n && memcmp(v.item[k].s, set, n) == 0 && v.item[k].path && v.item[k].path[0])
				return v.item[k].path;
	}
	return NULL;
}

/* Lists put what is prepended first, then what is explicit, then what is appended. */
static int rank(UsdListOp op) { return op == USD_PREPEND ? 0 : op == USD_EXPLICIT ? 1 : 2; }

static void follow(Usd *u, Ops *o, size_t from, size_t to, const char *field, const char *path, int depth)
{
	size_t i, k;
	int r;
	for (i = from; i < to; i++)
	{
		UsdLayer *l = o->op[i].layer;
		UsdLayer *stack = o->op[i].stack;
		const Map *map = o->op[i].map;
		const UsdValue v = usd_field(l, o->op[i].node, field);
		if (v.kind != USD_ITEMS)
			continue;
		for (r = 0; r < 3; r++)
			for (k = 0; k < v.count && u->mem.err == MESH_OK; k++)
			{
				const UsdItem *it = &v.item[k];
				const char *file = NULL, *at = it->s;
				UsdLayer *target = stack;
				if (it->op == USD_DELETE || rank(it->op) != r)
					continue;
				if (field[0] == 'r' || field[0] == 'p')
				{
					/* text writes a reference in the same file as a path only */
					file = it->s;
					at = it->path;
					if (!at && file && file[0] == '/')
					{
						at = file;
						file = NULL;
					}
				}
				if (file && file[0])
					target = open_file(u, l, file);
				if (!target)
					continue;
				if (!at || !at[0] || strcmp(at, "/") == 0)
					at = default_prim(u, target);
				if (!at)
					continue;
				add_site(u, o, target, at, path, target == stack ? map : NULL, depth);
				if (field[0] == 'i')
				{
					const char *scene = map_path(u, map, at);
					if (scene && scene != at)
						add_site(u, &u->implied, root_layer(u), scene, path, NULL, depth);
				}
			}
	}
}

/* What the opinions from..to of a prim bring from elsewhere. */
static void add_arcs(Usd *u, Ops *o, size_t from, size_t to, const char *path, int depth)
{
	size_t i;
	if (depth > MAX_ARCS || o->n > 4096)
		return;
	follow(u, o, from, to, "inheritPaths", path, depth);
	for (i = from; i < to && u->mem.err == MESH_OK; i++)
	{
		const Op op = o->op[i];
		const UsdNode *c;
		for (c = op.node->child; c; c = c->next)
		{
			const char *eq, *sel;
			size_t n;
			if (c->kind != USD_VARIANT || !c->has_spec || !(eq = strchr(c->name, '=')))
				continue;
			sel = selection(o, c->name + 1, (size_t)(eq - c->name) - 1);
			n = strlen(eq + 1);
			if (!sel || n != strlen(sel) + 1 || memcmp(sel, eq + 1, n - 1) != 0)
				continue;
			if (!push(u, o, op.layer, op.stack, c, op.map, ++u->sites))
				return;
			add_arcs(u, o, o->n - 1, o->n, path, depth + 1);
		}
	}
	follow(u, o, from, to, "references", path, depth);
	follow(u, o, from, to, "payload", path, depth);
	follow(u, o, from, to, "specializes", path, depth);
}

static const char *join(Usd *u, const char *path, const char *name)
{
	const size_t n = strcmp(path, "/") == 0 ? 0 : strlen(path);
	char *r = usd_alloc(&u->mem, n + strlen(name) + 2, 1);
	if (!r)
		return NULL;
	memcpy(r, path, n);
	r[n] = '/';
	strcpy(r + n + 1, name);
	return r;
}

/* All that is said of the child of a prim; known is one of its nodes, or NULL. */
static Ops compose_child(Usd *u, const Ops *o, const char *path, const char *name, const UsdNode *known)
{
	Ops c;
	size_t i, k, own;
	memset(&c, 0, sizeof(c));
	memset(&u->implied, 0, sizeof(u->implied));
	for (i = 0; i < o->n && u->mem.err == MESH_OK; i = k)
	{
		const size_t from = c.n;
		const unsigned int site = ++u->sites;
		for (k = i; k < o->n && o->op[k].site == o->op[i].site; k++)
		{
			const UsdNode *n = known && known->parent == o->op[k].node ? known : usd_child(o->op[k].node, USD_PRIM, name);
			if (n && !push(u, &c, o->op[k].layer, o->op[k].stack, n, o->op[k].map, site))
				return c;
		}
		if (c.n > from)
			add_arcs(u, &c, from, c.n, path, 0);
	}
	/* they come after what the scene says of the prim itself, before the rest */
	for (own = 0; own < c.n && c.op[own].site == c.op[0].site && c.op[own].stack == root_layer(u) && !c.op[own].map->rest && strcmp(c.op[own].map->from, "/") == 0; own++)
		;
	for (i = 0; i < u->implied.n && u->mem.err == MESH_OK; i++)
	{
		const Op op = u->implied.op[i];
		for (k = 0; k < c.n && c.op[k].node != op.node; k++)
			;
		if (k < c.n || !push(u, &c, op.layer, op.stack, op.node, op.map, op.site))
			continue;
		memmove(c.op + own + 1, c.op + own, (c.n - 1 - own) * sizeof(Op));
		c.op[own++] = op;
	}
	return c;
}

static Ops compose_root(Usd *u, UsdLayer *root)
{
	Ops o;
	Map *map = usd_alloc(&u->mem, 1, sizeof(Map));
	memset(&o, 0, sizeof(o));
	if (!map)
		return o;
	map->from = map->to = "/";
	add_layers(u, &o, root, root, "/", map, ++u->sites, 0);
	return o;
}

/* ------------------------------------------------------------------------- */
/* What a prim has                                                           */
/* ------------------------------------------------------------------------- */

/* The prim at a path of the scene. */
static Ops prim_at(Usd *u, const char *path)
{
	Ops o = compose_root(u, root_layer(u));
	UsdNodeKind kind;
	const char *name, *p = path, *at = "/";
	int depth = 0;
	while (o.n && path_step(u, &p, &kind, &name) && kind == USD_PRIM && depth++ < MAX_DEPTH)
	{
		at = join(u, at, name);
		if (!at)
			break;
		o = compose_child(u, &o, at, name, NULL);
	}
	return o;
}

static UsdValue get_from(const Ops *o, const char *name, const Op **from)
{
	UsdValue v;
	size_t i;
	memset(&v, 0, sizeof(v));
	for (i = 0; i < o->n; i++)
	{
		const UsdNode *p = usd_child(o->op[i].node, USD_PROPERTY, name);
		if (!p)
			continue;
		v = usd_field(o->op[i].layer, p, "timeSamples");
		if (v.kind == USD_NONE)
			v = usd_field(o->op[i].layer, p, "default");
		if (v.kind == USD_NONE)
			continue;
		if (from)
			*from = &o->op[i];
		if (v.kind == USD_BLOCK)
			v.kind = USD_NONE;
		return v;
	}
	return v;
}

static UsdValue get(const Ops *o, const char *name) { return get_from(o, name, NULL); }

/* Numbers of an attribute, comps for each item; none if it is of another kind. */
static UsdValue numbers(const Ops *o, const char *name, int comps)
{
	UsdValue v = get(o, name);
	if (v.kind != USD_NUMBERS || (v.count && v.comps != comps))
		memset(&v, 0, sizeof(v));
	return v;
}

static double scalar(const Ops *o, const char *name, double other)
{
	const UsdValue v = numbers(o, name, 1);
	return v.count ? v.num[0] : other;
}

static const char *text_of(const UsdValue *v) { return v->kind == USD_ITEMS && v->count && v->item[0].s ? v->item[0].s : ""; }

static const char *text(const Ops *o, const char *name)
{
	const UsdValue v = get(o, name);
	return text_of(&v);
}

/* A field of the prim itself, or of one of its properties. */
static UsdValue field_of(const Ops *o, const char *property, const char *name)
{
	UsdValue v;
	size_t i;
	memset(&v, 0, sizeof(v));
	for (i = 0; i < o->n && v.kind == USD_NONE; i++)
	{
		const UsdNode *n = property ? usd_child(o->op[i].node, USD_PROPERTY, property) : o->op[i].node;
		if (n)
			v = usd_field(o->op[i].layer, n, name);
	}
	return v;
}

static const char *type_of(const Ops *o)
{
	size_t i;
	for (i = 0; i < o->n; i++)
	{
		const UsdValue v = usd_field(o->op[i].layer, o->op[i].node, "typeName");
		if (text_of(&v)[0])
			return text_of(&v);
	}
	return "";
}

/* The paths a relationship or a connection leads to, in the scene. */
static UsdItem *targets(Usd *u, const Ops *o, const char *property, const char *field, size_t *count)
{
	size_t i, k;
	*count = 0;
	for (i = 0; i < o->n; i++)
	{
		const UsdNode *n = usd_child(o->op[i].node, USD_PROPERTY, property);
		UsdValue v;
		UsdItem *it;
		if (!n || !usd_has_field(n, field))
			continue;
		v = usd_field(o->op[i].layer, n, field);
		if (v.kind != USD_ITEMS)
			return NULL;
		it = usd_alloc(&u->mem, v.count, sizeof(UsdItem));
		if (!it)
			return NULL;
		for (k = 0; k < v.count; k++)
			if (v.item[k].op != USD_DELETE && (it[*count].s = map_path(u, o->op[i].map, v.item[k].s)) != NULL)
				(*count)++;
		return it;
	}
	return NULL;
}

static const char *target(Usd *u, const Ops *o, const char *property, const char *field)
{
	size_t n;
	const UsdItem *it = targets(u, o, property, field, &n);
	return n ? it[0].s : NULL;
}

/* ------------------------------------------------------------------------- */
/* Matrices                                                                  */
/* ------------------------------------------------------------------------- */

static void identity(double *m)
{
	int i;
	for (i = 0; i < 16; i++)
		m[i] = i % 5 == 0;
}

/* a first, then b; r may be one of them */
static void mul(double *r, const double *a, const double *b)
{
	double t[16];
	int i, k;
	for (i = 0; i < 4; i++)
		for (k = 0; k < 4; k++)
			t[i * 4 + k] = a[i * 4] * b[k] + a[i * 4 + 1] * b[4 + k] + a[i * 4 + 2] * b[8 + k] + a[i * 4 + 3] * b[12 + k];
	memcpy(r, t, sizeof(t));
}

static double det3(const double *m)
{
	return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
}

/* Of an affine matrix; 0 if it has none. */
static int invert(double *r, const double *m)
{
	const double d = det3(m);
	double t[16];
	int i, k;
	if (!(fabs(d) > 1e-300))
		return 0;
	for (i = 0; i < 3; i++)
		for (k = 0; k < 3; k++)
		{
			const int a = (k + 1) % 3, b = (k + 2) % 3, c = (i + 1) % 3, e = (i + 2) % 3;
			t[i * 4 + k] = (m[a * 4 + c] * m[b * 4 + e] - m[a * 4 + e] * m[b * 4 + c]) / d;
		}
	for (k = 0; k < 3; k++)
		t[12 + k] = -(m[12] * t[k] + m[13] * t[4 + k] + m[14] * t[8 + k]);
	t[3] = t[7] = t[11] = 0;
	t[15] = 1;
	memcpy(r, t, sizeof(t));
	return 1;
}

static void rotation(double *m, const double *q)
{
	double w = q[0], x = q[1], y = q[2], z = q[3];
	const double n = sqrt(w * w + x * x + y * y + z * z);
	identity(m);
	if (!(n > 0))
		return;
	w /= n;
	x /= n;
	y /= n;
	z /= n;
	m[0] = 1 - 2 * (y * y + z * z);
	m[1] = 2 * (x * y + w * z);
	m[2] = 2 * (x * z - w * y);
	m[4] = 2 * (x * y - w * z);
	m[5] = 1 - 2 * (x * x + z * z);
	m[6] = 2 * (y * z + w * x);
	m[8] = 2 * (x * z + w * y);
	m[9] = 2 * (y * z - w * x);
	m[10] = 1 - 2 * (x * x + y * y);
}

static void turn(double *m, int axis, double degrees)
{
	const double a = degrees * M_PI / 180, c = cos(a), s = sin(a);
	const int i = (axis + 1) % 3, k = (axis + 2) % 3;
	identity(m);
	m[i * 5] = m[k * 5] = c;
	m[i * 4 + k] = s;
	m[k * 4 + i] = -s;
}

/* scale, then rotation, then translation */
static void placed(double *m, const double *t, const double *q, const double *s)
{
	int i, k;
	rotation(m, q);
	for (i = 0; i < 3; i++)
	{
		for (k = 0; k < 3; k++)
			m[i * 4 + k] *= s[i];
		m[12 + i] = t[i];
	}
}

/* The place of a prim in its parent; 1 if it is one in the scene instead. */
static int local(const Ops *o, double *m)
{
	const UsdValue order = get(o, "xformOpOrder");
	size_t i;
	int reset = 0, k;
	identity(m);
	for (i = 0; order.kind == USD_ITEMS && i < order.count && i < 256; i++)
	{
		const char *name = order.item[i].s, *type;
		double t[16];
		UsdValue v;
		int inverse = 0;
		if (strcmp(name, "!resetXformStack!") == 0)
		{
			reset = 1;
			identity(m);
			continue;
		}
		if (strncmp(name, "!invert!", 8) == 0)
		{
			inverse = 1;
			name += 8;
		}
		if (strncmp(name, "xformOp:", 8) != 0)
			continue;
		type = name + 8;
		v = get(o, name);
		if (v.kind != USD_NUMBERS || !v.count)
			continue;
		identity(t);
		if (strncmp(type, "translate", 9) == 0 && v.comps == 3)
			for (k = 0; k < 3; k++)
				t[12 + k] = v.num[k];
		else if (strncmp(type, "scale", 5) == 0 && v.comps == 3)
			for (k = 0; k < 3; k++)
				t[k * 5] = v.num[k];
		else if (strncmp(type, "orient", 6) == 0 && v.comps == 4)
			rotation(t, v.num);
		else if (strncmp(type, "transform", 9) == 0 && v.comps == 16)
			memcpy(t, v.num, sizeof(t));
		else if (strncmp(type, "rotate", 6) == 0 && v.comps == 1 && type[6] >= 'X' && type[6] <= 'Z')
			turn(t, type[6] - 'X', v.num[0]);
		else if (strncmp(type, "rotate", 6) == 0 && v.comps == 3)
			for (k = 0; k < 3 && type[6 + k] >= 'X' && type[6 + k] <= 'Z'; k++)
			{
				double r[16];
				turn(r, type[6 + k] - 'X', v.num[type[6 + k] - 'X']);
				mul(t, t, r);
			}
		else
			continue;
		if (inverse && !invert(t, t))
			continue;
		mul(m, t, m);
	}
	return reset;
}

/* ------------------------------------------------------------------------- */
/* Materials                                                                 */
/* ------------------------------------------------------------------------- */

/* Follows a connection up to a shader: its prim, and the name of the output. An
 * input that ends in a value instead is given in value. */
static Ops source(Usd *u, Ops o, const char *input, const char **output, UsdValue *value, const Op **from)
{
	Ops none;
	int k;
	memset(&none, 0, sizeof(none));
	*output = NULL;
	memset(value, 0, sizeof(*value));
	for (k = 0; k < 16 && u->mem.err == MESH_OK; k++)
	{
		const char *to = target(u, &o, input, "connectionPaths"), *dot;
		char *prim;
		if (!to || !(dot = strchr(to, '.')))
		{
			*value = get_from(&o, input, from);
			return none;
		}
		prim = usd_alloc(&u->mem, (size_t)(dot - to) + 1, 1);
		if (!prim)
			return none;
		memcpy(prim, to, (size_t)(dot - to));
		o = prim_at(u, prim);
		if (!o.n)
			return none;
		input = dot + 1;
		if (strcmp(type_of(&o), "Shader") == 0)
		{
			*output = strncmp(input, "outputs:", 8) == 0 ? input + 8 : input;
			return o;
		}
	}
	return none;
}

static int add_picture(Usd *u, const Op *from, const char *file)
{
	const ZipEntry *e = find_file(u, from->layer, file);
	Picture *p;
	unsigned char *data;
	size_t size;
	int err;
	if (!e)
		return -1;
	for (p = u->pictures; p; p = p->next)
		if (p->entry == e)
			return p->index;
	p = usd_alloc(&u->keep, 1, sizeof(Picture));
	if (!p)
		return -1;
	p->entry = e;
	p->index = -1;
	p->next = u->pictures;
	u->pictures = p;
	err = mesh_zip_read(&u->zip, e, &data, &size);
	if (err == MESH_OK)
	{
		err = mesh_add_picture(u->m, data, size, &p->index);
		free(data);
	}
	/* a damaged picture leaves the colour of the material */
	if (err == MESH_ERR_MEMORY)
		u->mem.err = err;
	return p->index;
}

static MeshWrap wrap_of(const char *s) { return strcmp(s, "clamp") == 0 || strcmp(s, "black") == 0 ? MESH_CLAMP : strcmp(s, "mirror") == 0 ? MESH_MIRROR : MESH_REPEAT; }

/* The texture a shader reads, and the coordinates it reads it with. */
static void add_texture(Usd *u, Look *look, MeshMaterial *mat, const Ops *shader)
{
	const char *output;
	const Op *from = NULL;
	UsdValue v;
	Ops st;
	double a[6] = {1, 0, 0, 0, 1, 0};
	int k;

	source(u, *shader, "inputs:file", &output, &v, &from);
	if (!from || !text_of(&v)[0])
		return;
	mat->tex = add_picture(u, from, text_of(&v));
	if (mat->tex < 0)
	{
		/* (the default is black: a grey shows the shape) */
		v = numbers(shader, "inputs:fallback", 4);
		for (k = 0; k < 3; k++)
			mat->color[k] = v.count ? (float)v.num[k] : 0.5f;
		return;
	}
	v = numbers(shader, "inputs:scale", 4);
	for (k = 0; k < 3; k++)
		mat->color[k] = v.count ? (float)v.num[k] : 1;
	mat->wrap[0] = wrap_of(text(shader, "inputs:wrapS"));
	mat->wrap[1] = wrap_of(text(shader, "inputs:wrapT"));

	st = source(u, *shader, "inputs:st", &output, &v, NULL);
	if (st.n && strcmp(text(&st, "info:id"), "UsdTransform2d") == 0)
	{
		const UsdValue s = numbers(&st, "inputs:scale", 2), t = numbers(&st, "inputs:translation", 2);
		const double r = scalar(&st, "inputs:rotation", 0) * M_PI / 180, su = s.count ? s.num[0] : 1, sv = s.count ? s.num[1] : 1;
		a[0] = su * cos(r);
		a[1] = -sv * sin(r);
		a[2] = t.count ? t.num[0] : 0;
		a[3] = su * sin(r);
		a[4] = sv * cos(r);
		a[5] = t.count ? t.num[1] : 0;
		st = source(u, st, "inputs:in", &output, &v, NULL);
	}
	if (st.n && strncmp(text(&st, "info:id"), "UsdPrimvarReader", 16) == 0)
	{
		source(u, st, "inputs:varname", &output, &v, NULL);
		if (text_of(&v)[0])
			look->st = text_of(&v);
	}
	/* the pictures of USD start at the bottom */
	for (k = 0; k < 3; k++)
	{
		mat->uv[k] = (float)a[k];
		mat->uv[3 + k] = (float)-a[3 + k];
	}
	mat->uv[5] += 1;
}

static void read_look(Usd *u, Look *look)
{
	Ops o, shader, file;
	const char *output, *alpha;
	UsdValue v;
	MeshMaterial mat;
	double cutoff;
	int k, err;

	o = prim_at(u, look->path);
	shader = source(u, o, "outputs:surface", &output, &v, NULL);
	if (!shader.n)
		shader = source(u, o, "outputs:glslfx:surface", &output, &v, NULL);
	if (!shader.n || strcmp(text(&shader, "info:id"), "UsdPreviewSurface") != 0)
		return;

	mesh_material_default(&mat);
	mat.cull = 0;
	file = source(u, shader, "inputs:diffuseColor", &output, &v, NULL);
	look->vertex_color = 0;
	mat.color[0] = mat.color[1] = mat.color[2] = 0.18f;
	if (file.n && strcmp(text(&file, "info:id"), "UsdUVTexture") == 0)
		add_texture(u, look, &mat, &file);
	else if (file.n && strncmp(text(&file, "info:id"), "UsdPrimvarReader", 16) == 0)
	{
		look->vertex_color = 1;
		mat.color[0] = mat.color[1] = mat.color[2] = 1;
	}
	else if (v.kind == USD_NUMBERS && v.count && v.comps == 3)
		for (k = 0; k < 3; k++)
			mat.color[k] = (float)v.num[k];

	shader = source(u, o, "outputs:surface", &output, &v, NULL);
	cutoff = shader.n ? scalar(&shader, "inputs:opacityThreshold", 0) : 0;
	file = source(u, shader, "inputs:opacity", &alpha, &v, NULL);
	if (file.n)
	{
		/* the alpha of the same picture; another one is not read */
		const char *name;
		const Op *from = NULL;
		if (alpha && strcmp(alpha, "a") == 0 && mat.tex >= 0)
		{
			source(u, file, "inputs:file", &name, &v, &from);
			if (from && add_picture(u, from, text_of(&v)) == mat.tex)
				mat.alpha = cutoff > 0 ? MESH_MASK : MESH_BLEND;
			mat.cutoff = (float)cutoff;
		}
	}
	else if (v.kind == USD_NUMBERS && v.count && v.num[0] < 1)
	{
		if (cutoff > 0)
			mat.color[3] = v.num[0] < cutoff ? 0 : 1;
		else
			mat.color[3] = v.num[0] > 0 ? (float)v.num[0] : 0;
		if (mat.color[3] < 1)
			mat.alpha = MESH_BLEND;
	}
	for (k = 0; k < 4; k++)
		if (!(mat.color[k] >= 0))
			mat.color[k] = 0;
	if (u->mem.err != MESH_OK)
		return;
	err = mesh_grow((void **)&u->m->mat, &u->m->cmat, u->m->nmat, 1, sizeof(MeshMaterial));
	if (err != MESH_OK)
	{
		u->mem.err = err;
		return;
	}
	u->m->mat[u->m->nmat] = mat;
	look->mat = (unsigned int)u->m->nmat++;
	u->m->colored = 1;
}

static const char *kept(Usd *u, const char *s)
{
	char *r = usd_alloc(&u->keep, strlen(s) + 1, 1);
	if (r)
		strcpy(r, s);
	else
		u->mem.err = MESH_ERR_MEMORY;
	return r;
}

static const Look *look_of(Usd *u, const char *path)
{
	Look *look;
	UsdMark mark;
	for (look = u->looks; look; look = look->next)
		if (strcmp(look->path, path) == 0)
			return look;
	look = usd_alloc(&u->keep, 1, sizeof(Look));
	if (!look || !(look->path = kept(u, path)))
	{
		u->mem.err = MESH_ERR_MEMORY;
		return NULL;
	}
	look->st = "st";
	look->vertex_color = 1;
	look->next = u->looks;
	u->looks = look;
	mark = usd_mark(&u->mem);
	read_look(u, look);
	look->st = kept(u, look->st);
	usd_release(&u->mem, mark);
	return u->mem.err == MESH_OK ? look : NULL;
}

/* ------------------------------------------------------------------------- */
/* Shapes                                                                    */
/* ------------------------------------------------------------------------- */

static void place(MeshVertex *v, const double *m, const double *inverse)
{
	double p[3], n[3], len = 0;
	int k;
	for (k = 0; k < 3; k++)
	{
		p[k] = v->p[0] * m[k] + v->p[1] * m[4 + k] + v->p[2] * m[8 + k] + m[12 + k];
		/* normals go through the inverse, transposed */
		n[k] = inverse ? v->n[0] * inverse[k * 4] + v->n[1] * inverse[k * 4 + 1] + v->n[2] * inverse[k * 4 + 2] : 0;
		len += n[k] * n[k];
	}
	len = sqrt(len);
	for (k = 0; k < 3; k++)
	{
		v->p[k] = (float)p[k];
		v->n[k] = len > 0 ? (float)(n[k] / len) : 0;
	}
}

static int too_many(Usd *u, double vertices)
{
	if (u->m->nv + vertices <= MAX_VERTICES)
		return 0;
	u->mem.err = MESH_ERR_MEMORY;
	return 1;
}

static void failed(Usd *u, int err)
{
	if (err != MESH_OK && u->mem.err == MESH_OK)
		u->mem.err = err;
}

typedef enum { AS_CONSTANT = 0, AS_UNIFORM, AS_VERTEX, AS_CORNER } Spread;

typedef struct
{
	UsdValue v, index;
	Spread spread;
} Var;

/* The coordinates of the texture of a look. */
typedef struct Coords
{
	const Look *look;
	Var v;
	struct Coords *next;
} Coords;

/* An attribute spread on a mesh, comps numbers wide; v.count is 0 without one. */
static Var spread(const Ops *o, Usd *u, const char *name, int comps, size_t faces, size_t points, size_t corners)
{
	Var r;
	UsdValue how;
	const char *s;
	char *index = usd_alloc(&u->mem, strlen(name) + 9, 1);
	size_t n;
	memset(&r, 0, sizeof(r));
	if (!index)
		return r;
	strcpy(index, name);
	strcat(index, ":indices");
	r.v = numbers(o, name, comps);
	if (!r.v.count)
		return r;
	if (strncmp(name, "primvars:", 9) == 0)
		r.index = numbers(o, index, 1);
	n = r.index.count ? r.index.count : r.v.count;
	how = field_of(o, name, "interpolation");
	s = text_of(&how);
	if (strcmp(s, "faceVarying") == 0)
		r.spread = AS_CORNER;
	else if (strcmp(s, "vertex") == 0 || strcmp(s, "varying") == 0)
		r.spread = AS_VERTEX;
	else if (strcmp(s, "uniform") == 0)
		r.spread = AS_UNIFORM;
	else if (strcmp(s, "constant") == 0)
		r.spread = AS_CONSTANT;
	else
		r.spread = n == 1 ? AS_CONSTANT : n == points ? AS_VERTEX : n == corners ? AS_CORNER : n == faces ? AS_UNIFORM : AS_CONSTANT;
	/* one that is too short is not used */
	if (n < (r.spread == AS_CORNER ? corners : r.spread == AS_VERTEX ? points : r.spread == AS_UNIFORM ? faces : 1))
		r.v.count = 0;
	return r;
}

static const double *item(const Var *r, size_t face, size_t point, size_t corner)
{
	size_t i = r->spread == AS_CORNER ? corner : r->spread == AS_VERTEX ? point : r->spread == AS_UNIFORM ? face : 0;
	if (!r->v.count)
		return NULL;
	if (r->index.count)
	{
		const double d = r->index.num[i];
		if (!(d >= 0 && d < (double)r->v.count))
			return NULL;
		i = (size_t)d;
	}
	return i < r->v.count ? r->v.num + i * (size_t)r->v.comps : NULL;
}

static void set_color(MeshVertex *v, const double *c)
{
	int k;
	for (k = 0; c && k < 3; k++)
		v->c[k] = mesh_linear_to_srgb8(c[k] > 0 ? c[k] < 1 ? c[k] : 1 : 0);
}

/* The matrices of the joints of a mesh: from its points to those of the skeleton,
 * and then of the scene. NULL if it has none. */
static double *joints_of(Usd *u, const Ops *mesh, const char *path, size_t *count)
{
	Ops skel, anim, at;
	UsdValue names, bind, rest, own, moved, t, r, s;
	double world[16], geom[16], *all, *out;
	const char *source_path, *p, *name;
	size_t i, k, n;
	UsdNodeKind kind;

	skel = prim_at(u, path);
	names = get(&skel, "joints");
	n = names.kind == USD_ITEMS ? names.count : 0;
	bind = numbers(&skel, "bindTransforms", 16);
	rest = numbers(&skel, "restTransforms", 16);
	if (!n || bind.count != n)
		return NULL;
	all = usd_alloc(&u->mem, n, 16 * sizeof(double));
	if (!all)
		return NULL;
	memset(&anim, 0, sizeof(anim));
	source_path = target(u, mesh, "skel:animationSource", "targetPaths");
	if (!source_path)
		source_path = target(u, &skel, "skel:animationSource", "targetPaths");
	if (source_path)
		anim = prim_at(u, source_path);
	moved = get(&anim, "joints");
	t = numbers(&anim, "translations", 3);
	r = numbers(&anim, "rotations", 4);
	s = numbers(&anim, "scales", 3);
	if (moved.kind != USD_ITEMS || t.count != moved.count || r.count != moved.count || s.count != moved.count)
		moved.count = 0;
	if (!moved.count && rest.count != n)
		return NULL;
	for (i = 0; i < n; i++)
	{
		double *m = all + i * 16;
		size_t len, best = n;
		if (rest.count == n)
			memcpy(m, rest.num + i * 16, 16 * sizeof(double));
		else
			identity(m);
		/* (they are most often in the same order) */
		for (k = 0; k < moved.count; k++)
		{
			const size_t q = (i + k) % moved.count;
			if (strcmp(moved.item[q].s, names.item[i].s) == 0)
			{
				placed(m, t.num + q * 3, r.num + q * 4, s.num + q * 3);
				break;
			}
		}
		/* the parent is the joint whose path starts this one */
		for (len = strlen(names.item[i].s); len;)
		{
			while (len && names.item[i].s[len - 1] != '/')
				len--;
			if (!len)
				break;
			len--;
			for (k = i; k-- > 0;)
				if (strlen(names.item[k].s) == len && memcmp(names.item[k].s, names.item[i].s, len) == 0)
				{
					best = k;
					break;
				}
			if (best < n)
				break;
		}
		if (best < n)
			mul(m, m, all + best * 16);
		if (u->mem.err != MESH_OK)
			return NULL;
	}

	/* where the skeleton is */
	identity(world);
	at = compose_root(u, root_layer(u));
	for (p = path, name = "/", source_path = "/"; path_step(u, &p, &kind, &name) && kind == USD_PRIM;)
	{
		double m[16];
		source_path = join(u, source_path, name);
		if (!source_path)
			return NULL;
		at = compose_child(u, &at, source_path, name, NULL);
		if (local(&at, m))
			memcpy(world, m, sizeof(m));
		else
			mul(world, m, world);
	}

	identity(geom);
	t = numbers(mesh, "primvars:skel:geomBindTransform", 16);
	if (t.count)
		memcpy(geom, t.num, sizeof(geom));
	own = get(mesh, "skel:joints");
	*count = own.kind == USD_ITEMS && own.count ? own.count : n;
	out = usd_alloc(&u->mem, *count, 16 * sizeof(double));
	if (!out)
		return NULL;
	for (i = 0; i < *count; i++)
	{
		size_t from = i;
		double inverse[16];
		if (*count == own.count && own.kind == USD_ITEMS)
			for (from = 0; from < n && strcmp(names.item[from].s, own.item[i].s) != 0; from++)
				;
		identity(out + i * 16);
		if (from >= n || !invert(inverse, bind.num + from * 16))
			continue;
		mul(out + i * 16, geom, inverse);
		mul(out + i * 16, out + i * 16, all + from * 16);
		mul(out + i * 16, out + i * 16, world);
	}
	return u->mem.err == MESH_OK ? out : NULL;
}

/* Points moved by their joints, and the matrix that each has gone through. */
static void skin(const double *joints, size_t njoint, const Var *index, const Var *weight, size_t per, size_t point, const double *still, double *m)
{
	double sum = 0;
	size_t k;
	int q;
	memset(m, 0, 16 * sizeof(double));
	for (k = 0; k < per; k++)
	{
		const size_t at = (index->spread == AS_CONSTANT ? 0 : point) * per + k;
		const double j = index->v.num[at], w = weight->v.num[at];
		if (!(w > 0) || !(j >= 0 && j < (double)njoint))
			continue;
		sum += w;
		for (q = 0; q < 16; q++)
			m[q] += w * joints[(size_t)j * 16 + (size_t)q];
	}
	if (!(sum > 0))
	{
		memcpy(m, still, 16 * sizeof(double));
		return;
	}
	for (q = 0; q < 16; q++)
		m[q] /= sum;
}

static void add_mesh(Usd *u, const Ops *o, const char *path, const State *st)
{
	const UsdValue points = numbers(o, "points", 3), counts = numbers(o, "faceVertexCounts", 1), index = numbers(o, "faceVertexIndices", 1);
	const UsdValue holes = numbers(o, "holeIndices", 1);
	const int left = strcmp(text(o, "orientation"), "leftHanded") == 0;
	const int smooth = strcmp(text(o, "subdivisionScheme"), "none") != 0;
	const Look *look = st->material ? look_of(u, st->material) : NULL;
	Mesh *m = u->m;
	Var normal, color, jindex, jweight;
	Coords *coords = NULL, *uv = NULL;
	double inverse[16], *joints = NULL, *smoothed = NULL;
	const Look **of = NULL;
	const int has_inverse = invert(inverse, st->m), flip = (det3(st->m) < 0) != left;
	const size_t base = m->nv;
	MeshVertex *v;
	size_t f, i, k, njoint = 0, per = 0, corners = 0;
	int err, colored = 0;
	unsigned char *hole = NULL;

	if (!points.count || !counts.count || !index.count || u->mem.err != MESH_OK)
		return;
	for (f = 0; f < counts.count; f++)
	{
		if (!(counts.num[f] >= 0) || counts.num[f] > (double)(index.count - corners))
		{
			u->broken = 1;
			return;
		}
		corners += (size_t)counts.num[f];
	}
	for (i = 0; i < corners; i++)
		if (!(index.num[i] >= 0 && index.num[i] < (double)points.count))
		{
			u->broken = 1;
			return;
		}
	if (too_many(u, (double)corners))
		return;
	normal = spread(o, u, "primvars:normals", 3, counts.count, points.count, corners);
	if (!normal.v.count)
		normal = spread(o, u, "normals", 3, counts.count, points.count, corners);
	color = spread(o, u, "primvars:displayColor", 3, counts.count, points.count, corners);
	memset(&jindex, 0, sizeof(jindex));
	memset(&jweight, 0, sizeof(jweight));

	/* a look for some of the faces */
	of = usd_alloc(&u->mem, counts.count, sizeof(*of));
	hole = usd_alloc(&u->mem, counts.count, 1);
	if (!of || !hole)
		return;
	for (f = 0; f < counts.count; f++)
		of[f] = look;
	for (i = 0; i < holes.count; i++)
		if (holes.num[i] >= 0 && holes.num[i] < (double)counts.count)
			hole[(size_t)holes.num[i]] = 1;
	for (i = 0; i < o->n && u->mem.err == MESH_OK; i++)
	{
		const UsdNode *c;
		for (c = o->op[i].node->child; c && !st->strong; c = c->next)
		{
			Ops part;
			UsdValue faces;
			const char *sub, *to;
			const Look *l;
			if (c->kind != USD_PRIM || !c->has_spec || !(sub = join(u, path, c->name)))
				continue;
			part = compose_child(u, o, sub, c->name, c);
			if (strcmp(type_of(&part), "GeomSubset") != 0 || !(to = target(u, &part, "material:binding", "targetPaths")))
				continue;
			faces = numbers(&part, "indices", 1);
			l = look_of(u, to);
			for (k = 0; k < faces.count; k++)
				if (faces.num[k] >= 0 && faces.num[k] < (double)counts.count)
					of[(size_t)faces.num[k]] = l;
		}
	}
	if (u->mem.err != MESH_OK)
		return;

	/* the skeleton */
	if (st->skeleton)
	{
		const UsdValue w = get(o, "primvars:skel:jointWeights"), j = get(o, "primvars:skel:jointIndices");
		if (w.kind == USD_NUMBERS && j.kind == USD_NUMBERS && w.count == j.count && w.comps == 1 && j.comps == 1 && w.count)
		{
			const UsdValue how = field_of(o, "primvars:skel:jointIndices", "interpolation");
			const int constant = strcmp(text_of(&how), "constant") == 0;
			per = constant ? w.count : w.count / points.count;
			jindex.v = j;
			jweight.v = w;
			jindex.spread = constant ? AS_CONSTANT : AS_VERTEX;
			if (per)
				joints = joints_of(u, o, st->skeleton, &njoint);
			if (!njoint)
				joints = NULL;
		}
	}

	/* the normals of a subdivision surface */
	if (!normal.v.count && smooth)
	{
		size_t c = 0;
		smoothed = usd_alloc(&u->mem, points.count, 3 * sizeof(double));
		if (!smoothed)
			return;
		for (f = 0; f < counts.count; f++)
		{
			const size_t n = (size_t)counts.num[f];
			double s[3] = {0, 0, 0};
			for (i = 0; i < n; i++)
			{
				const double *a = points.num + (size_t)index.num[c + i] * 3, *b = points.num + (size_t)index.num[c + (i + 1) % n] * 3;
				s[0] += a[1] * b[2] - a[2] * b[1];
				s[1] += a[2] * b[0] - a[0] * b[2];
				s[2] += a[0] * b[1] - a[1] * b[0];
			}
			for (i = 0; i < n; i++)
				for (k = 0; k < 3; k++)
					smoothed[(size_t)index.num[c + i] * 3 + k] += left ? -s[k] : s[k];
			c += n;
		}
	}

	err = mesh_add_vertices(m, corners, &v);
	failed(u, err);
	if (err != MESH_OK)
		return;
	for (f = 0, i = 0; f < counts.count && u->mem.err == MESH_OK; f++)
	{
		const size_t n = (size_t)counts.num[f], first = m->nt;
		const Look *l = of[f];
		size_t c;
		if (!l || !l->mat || m->mat[l->mat].tex < 0)
			uv = NULL;
		else if (!uv || uv->look != l)
		{
			for (uv = coords; uv && uv->look != l; uv = uv->next)
				;
			if (!uv)
			{
				char *name = usd_alloc(&u->mem, strlen(l->st) + 10, 1);
				uv = usd_alloc(&u->mem, 1, sizeof(*uv));
				if (!name || !uv)
					return;
				strcpy(name, "primvars:");
				strcat(name, l->st);
				uv->look = l;
				uv->v = spread(o, u, name, 2, counts.count, points.count, corners);
				uv->next = coords;
				coords = uv;
			}
		}
		for (c = 0; c < n; c++, i++)
		{
			const size_t p = (size_t)index.num[i];
			const double *q;
			for (k = 0; k < 3; k++)
				v[i].p[k] = (float)points.num[p * 3 + k];
			q = smoothed ? smoothed + p * 3 : item(&normal, f, p, i);
			for (k = 0; q && k < 3; k++)
				v[i].n[k] = (float)q[k];
			if (uv && (q = item(&uv->v, f, p, i)) != NULL)
				for (k = 0; k < 2; k++)
					v[i].t[k] = (float)q[k];
			if (!l || l->vertex_color)
			{
				q = item(&color, f, p, i);
				if (!q)
					q = st->color;
				set_color(&v[i], q);
				colored |= q != NULL;
			}
			if (joints)
			{
				double w[16], wi[16];
				skin(joints, njoint, &jindex, &jweight, per, p, st->m, w);
				place(&v[i], w, invert(wi, w) ? wi : NULL);
			}
			else
				place(&v[i], st->m, has_inverse ? inverse : NULL);
		}
		if (hole[f])
			continue;
		for (c = 2; c < n && err == MESH_OK; c++)
		{
			const size_t a = base + i - n;
			err = mesh_add_triangle(m, a, a + c - 1, a + c, l ? l->mat : 0);
		}
		failed(u, err);
		if (n > 3)
			mesh_cut_polygon(m, first);
		for (k = first; flip && k < m->nt; k++)
		{
			const unsigned int swap = m->t[k].v[1];
			m->t[k].v[1] = m->t[k].v[2];
			m->t[k].v[2] = swap;
		}
	}
	if (colored)
		m->colored = 1;
}

/* A shape made by turning a line around an axis: r and z of each point. Round, the
 * normals start from a point of the axis; otherwise each segment has its own. */
static void add_turned(Usd *u, const State *st, const double (*line)[2], size_t n, char axis, int round, double centre)
{
	const size_t sides = 48;
	const Look *look = st->material ? look_of(u, st->material) : NULL;
	const int a = axis == 'X' ? 1 : axis == 'Y' ? 2 : 0, flip = det3(st->m) < 0;
	double inverse[16];
	const int has_inverse = invert(inverse, st->m);
	size_t i, k;
	if (too_many(u, (double)(n * sides * 4)))
		return;
	for (i = 0; i + 1 < n && u->mem.err == MESH_OK; i++)
	{
		const double dr = line[i + 1][0] - line[i][0], dz = line[i + 1][1] - line[i][1];
		MeshVertex *v;
		const size_t base = u->m->nv;
		int err = mesh_add_vertices(u->m, (sides + 1) * 2, &v), q;
		failed(u, err);
		if (err != MESH_OK)
			return;
		for (k = 0; k <= sides; k++)
			for (q = 0; q < 2; q++)
			{
				MeshVertex *w = &v[k * 2 + (size_t)q];
				const double t = 2 * M_PI * (double)(k % sides) / (double)sides, c = cos(t), s = sin(t);
				const double r = line[i + (size_t)q][0], z = line[i + (size_t)q][1];
				double nr = dz, nz = -dr;
				if (round)
				{
					nr = r;
					nz = z - centre;
				}
				w->p[a] = (float)(r * c);
				w->p[(a + 1) % 3] = (float)(r * s);
				w->p[(a + 2) % 3] = (float)z;
				w->n[a] = (float)(nr * c);
				w->n[(a + 1) % 3] = (float)(nr * s);
				w->n[(a + 2) % 3] = (float)nz;
				if (!look || look->vertex_color)
				{
					set_color(w, st->color);
					if (st->color)
						u->m->colored = 1;
				}
				place(w, st->m, has_inverse ? inverse : NULL);
			}
		for (k = 0; k < sides && err == MESH_OK; k++)
		{
			const size_t b = base + k * 2;
			const size_t x[2][3] = {{b, b + 2, b + 3}, {b, b + 3, b + 1}};
			for (q = 0; q < 2 && err == MESH_OK; q++)
			{
				if (line[i + (size_t)q][0] == 0)
					continue;
				err = mesh_add_triangle(u->m, x[q][0], x[q][flip ? 2 : 1], x[q][flip ? 1 : 2], look ? look->mat : 0);
			}
		}
		failed(u, err);
	}
}

/* The ball from an angle to another, its centre at z. */
static size_t arc(double (*line)[2], size_t n, double radius, double z, double from, double to)
{
	const size_t steps = 24;
	size_t i;
	for (i = 0; i <= steps; i++, n++)
	{
		const double t = from + (to - from) * (double)i / (double)steps;
		line[n][0] = fabs(cos(t)) < 1e-9 ? 0 : radius * cos(t);
		line[n][1] = z + radius * sin(t);
	}
	return n;
}

static void add_box(Usd *u, const State *st, double x, double y, double z)
{
	const Look *look = st->material ? look_of(u, st->material) : NULL;
	const double half[3] = {x / 2, y / 2, z / 2};
	const int flip = det3(st->m) < 0;
	double inverse[16];
	const int has_inverse = invert(inverse, st->m);
	int a, side, q, k;
	for (a = 0; a < 3; a++)
	{
		if (half[(a + 1) % 3] == 0 || half[(a + 2) % 3] == 0)
			continue;
		for (side = 0; side < (half[a] == 0 ? 1 : 2) && u->mem.err == MESH_OK; side++)
		{
			const size_t base = u->m->nv;
			MeshVertex *v;
			int err = mesh_add_vertices(u->m, 4, &v);
			failed(u, err);
			if (err != MESH_OK)
				return;
			for (q = 0; q < 4; q++)
			{
				const int s = q == 1 || q == 2 ? 1 : -1, t = q >= 2 ? 1 : -1, w = side ? -1 : 1;
				v[q].p[a] = (float)(w * half[a]);
				v[q].p[(a + 1) % 3] = (float)(s * w * half[(a + 1) % 3]);
				v[q].p[(a + 2) % 3] = (float)(t * half[(a + 2) % 3]);
				v[q].n[a] = (float)w;
				v[q].t[0] = s > 0;
				v[q].t[1] = t > 0;
				if (!look || look->vertex_color)
				{
					set_color(&v[q], st->color);
					if (st->color)
						u->m->colored = 1;
				}
				place(&v[q], st->m, has_inverse ? inverse : NULL);
			}
			for (k = 0; k < 2 && err == MESH_OK; k++)
				err = mesh_add_triangle(u->m, base, base + (size_t)(k + (flip ? 2 : 1)), base + (size_t)(k + (flip ? 1 : 2)), look ? look->mat : 0);
			failed(u, err);
		}
	}
}

static void add_points(Usd *u, const Ops *o, const State *st)
{
	const UsdValue p = numbers(o, "points", 3);
	const Var color = spread(o, u, "primvars:displayColor", 3, 0, p.count, 0);
	MeshVertex *v;
	size_t i;
	int k, err;
	if (!p.count || too_many(u, (double)p.count))
		return;
	err = mesh_add_vertices(u->m, p.count, &v);
	failed(u, err);
	for (i = 0; i < p.count && err == MESH_OK; i++)
	{
		const double *c = item(&color, 0, i, 0);
		for (k = 0; k < 3; k++)
			v[i].p[k] = (float)p.num[i * 3 + (size_t)k];
		if (!c)
			c = st->color;
		set_color(&v[i], c);
		if (c)
			u->m->colored = 1;
		place(&v[i], st->m, NULL);
	}
}

/* ------------------------------------------------------------------------- */
/* The scene                                                                 */
/* ------------------------------------------------------------------------- */

static void draw(Usd *u, const Ops *o, const char *path, const State *above, int depth);

static void add_instances(Usd *u, const Ops *o, const char *path, const State *st, int depth)
{
	const UsdValue which = numbers(o, "protoIndices", 1), t = numbers(o, "positions", 3), s = numbers(o, "scales", 3);
	const UsdValue ids = numbers(o, "ids", 1), hidden = numbers(o, "invisibleIds", 1);
	UsdValue r = numbers(o, "orientationsf", 4);
	static const double none[4] = {1, 0, 0, 0}, one[3] = {1, 1, 1};
	size_t n, i, k;
	const UsdItem *to = targets(u, o, "prototypes", "targetPaths", &n);
	Ops *proto;
	State *in;

	if (!r.count)
		r = numbers(o, "orientations", 4);
	if (!to || !n || !which.count || t.count < which.count || u->instances > 8)
		return;
	proto = usd_alloc(&u->mem, n, sizeof(Ops));
	in = usd_alloc(&u->mem, 1, sizeof(State));
	if (!proto || !in)
		return;
	for (i = 0; i < n; i++)
	{
		const size_t len = strlen(to[i].s);
		/* what holds the instances cannot be one of them */
		if (strncmp(path, to[i].s, len) != 0 || (path[len] && path[len] != '/'))
			proto[i] = prim_at(u, to[i].s);
	}
	u->instances++;
	for (i = 0; i < which.count && u->mem.err == MESH_OK; i++)
	{
		const size_t p = which.num[i] >= 0 && which.num[i] < (double)n ? (size_t)which.num[i] : n;
		const double id = i < ids.count ? ids.num[i] : (double)i;
		double m[16];
		for (k = 0; k < hidden.count && hidden.num[k] != id; k++)
			;
		if (p == n || k < hidden.count)
			continue;
		*in = *st;
		placed(m, t.num + i * 3, i < r.count ? r.num + i * 4 : none, i < s.count ? s.num + i * 3 : one);
		mul(in->m, m, st->m);
		draw(u, &proto[p], to[p].s, in, depth + 1);
	}
	u->instances--;
}

static int is_drawn(const Ops *o)
{
	size_t i;
	int def = 0;
	const UsdValue active = field_of(o, NULL, "active");
	if (active.kind == USD_NUMBERS && active.count && active.num[0] == 0)
		return 0;
	for (i = 0; i < o->n; i++)
	{
		const UsdValue v = usd_field(o->op[i].layer, o->op[i].node, "specifier");
		if (v.kind != USD_NUMBERS || !v.count || v.num[0] == 1)
			continue;
		if (v.num[0] == 0)
			def = 1;
		/* a class; what inherits from one says def before it */
		else if (!def)
			return 0;
	}
	return def;
}

static void draw_children(Usd *u, const Ops *o, const char *path, const State *st, int depth)
{
	size_t i, k;
	for (i = 0; i < o->n; i++)
	{
		const UsdNode *c;
		for (c = o->op[i].node->child; c && u->mem.err == MESH_OK; c = c->next)
		{
			const UsdMark mark = usd_mark(&u->mem);
			const char *sub;
			Ops child;
			if (c->kind != USD_PRIM || !c->has_spec)
				continue;
			for (k = 0; k < i && !usd_child(o->op[k].node, USD_PRIM, c->name); k++)
				;
			if (k < i)
				continue;
			sub = join(u, path, c->name);
			if (!sub)
				return;
			child = compose_child(u, o, sub, c->name, c);
			if (is_drawn(&child))
				draw(u, &child, sub, st, depth + 1);
			usd_release(&u->mem, mark);
		}
	}
}

static void draw(Usd *u, const Ops *o, const char *path, const State *above, int depth)
{
	State *st;
	const char *type, *s;
	double m[16];
	UsdValue v;

	if (++u->prims > MAX_PRIMS || depth > MAX_DEPTH)
	{
		failed(u, depth > MAX_DEPTH ? MESH_ERR_VARIANT : MESH_ERR_MEMORY);
		return;
	}
	if (strcmp(text(o, "visibility"), "invisible") == 0)
		return;
	s = text(o, "purpose");
	if (strcmp(s, "guide") == 0 || strcmp(s, "proxy") == 0)
		return;
	type = type_of(o);
	if (strcmp(type, "Material") == 0 || strcmp(type, "Skeleton") == 0 || strcmp(type, "SkelAnimation") == 0)
		return;
	st = usd_alloc(&u->mem, 1, sizeof(State));
	if (!st)
		return;
	*st = *above;
	if (local(o, m))
		memcpy(st->m, m, sizeof(m));
	else
		mul(st->m, m, above->m);
	s = target(u, o, "material:binding:preview", "targetPaths");
	if (!s)
		s = target(u, o, "material:binding", "targetPaths");
	if (s && !st->strong)
	{
		v = field_of(o, "material:binding", "bindMaterialAs");
		st->material = s;
		st->strong = strcmp(text_of(&v), "strongerThanDescendants") == 0;
	}
	if ((s = target(u, o, "skel:skeleton", "targetPaths")) != NULL)
		st->skeleton = s;
	v = numbers(o, "primvars:displayColor", 3);
	if (v.count == 1)
		st->color = v.num;

	if (strcmp(type, "PointInstancer") == 0)
	{
		add_instances(u, o, path, st, depth);
		return;
	}
	if (u->points)
	{
		if (strcmp(type, "Points") == 0)
			add_points(u, o, st);
	}
	else if (strcmp(type, "Mesh") == 0)
		add_mesh(u, o, path, st);
	else if (strcmp(type, "Cube") == 0)
	{
		const double size = scalar(o, "size", 2);
		add_box(u, st, size, size, size);
	}
	else if (strcmp(type, "Plane") == 0)
	{
		const char axis = text(o, "axis")[0];
		const double w = scalar(o, "width", 2), l = scalar(o, "length", 2);
		add_box(u, st, axis == 'X' ? 0 : w, axis == 'Y' ? 0 : l, axis == 'X' ? w : axis == 'Y' ? l : 0);
	}
	else if (strcmp(type, "Sphere") == 0 || strcmp(type, "Cylinder") == 0 || strcmp(type, "Cone") == 0 || strcmp(type, "Capsule") == 0)
	{
		const int capsule = type[1] == 'a', sphere = type[0] == 'S';
		const double r = scalar(o, "radius", capsule ? 0.5 : 1), h = scalar(o, "height", capsule ? 1 : 2) / 2;
		const char axis = sphere ? 'Z' : text(o, "axis")[0];
		double line[64][2];
		size_t n;
		if (!(r > 0) || (!sphere && !(h >= 0)))
			;
		else if (sphere)
		{
			n = arc(line, 0, r, 0, -M_PI / 2, M_PI / 2);
			add_turned(u, st, (const double(*)[2])line, n, axis, 1, 0);
		}
		else if (capsule)
		{
			n = arc(line, 0, r, -h, -M_PI / 2, 0);
			add_turned(u, st, (const double(*)[2])line, n, axis, 1, -h);
			line[0][0] = line[1][0] = r;
			line[0][1] = -h;
			line[1][1] = h;
			add_turned(u, st, (const double(*)[2])line, 2, axis, 0, 0);
			n = arc(line, 0, r, h, 0, M_PI / 2);
			add_turned(u, st, (const double(*)[2])line, n, axis, 1, h);
		}
		else
		{
			line[0][0] = 0;
			line[0][1] = line[1][1] = -h;
			line[1][0] = r;
			line[2][0] = type[1] == 'o' ? 0 : r;
			line[2][1] = line[3][1] = h;
			line[3][0] = 0;
			add_turned(u, st, (const double(*)[2])line, type[1] == 'o' ? 3 : 4, axis, 0, 0);
		}
	}
	draw_children(u, o, path, st, depth);
}

int mesh_load_usd(Mesh *m, const unsigned char *data, size_t size)
{
	Usd u;
	UsdLayer *root = NULL, *l;
	unsigned char *own = NULL;
	const char *name = "";
	size_t n = size, i;
	const UsdMark start = {NULL, 0};
	State *st;
	int err = MESH_OK;

	memset(&u, 0, sizeof(u));
	u.m = m;
	if (size >= 4 && memcmp(data, "PK\3\4", 4) == 0)
	{
		const ZipEntry *e = NULL;
		err = mesh_zip_open(&u.zip, data, size);
		/* the first file is the scene; it is looked for, as some have a folder first */
		for (i = 0; i < u.zip.n && !e && err == MESH_OK; i++)
		{
			const ZipEntry *q = &u.zip.e[i];
			if (q->len > 5 && q->name[q->len - 5] == '.' && memcmp(q->name + q->len - 4, "usd", 3) == 0)
				e = q;
			else if (q->len > 4 && memcmp(q->name + q->len - 4, ".usd", 4) == 0)
				e = q;
		}
		if (err == MESH_OK && !e)
			err = MESH_ERR_BITSTREAM;
		if (err == MESH_OK)
		{
			char *s = usd_alloc(&u.keep, e->len + 1, 1);
			if (s)
				memcpy(s, e->name, e->len);
			name = s;
			err = s ? mesh_zip_read(&u.zip, e, &own, &n) : MESH_ERR_MEMORY;
		}
	}
	else
	{
		own = malloc(size + 1);
		if (!own)
			err = MESH_ERR_MEMORY;
		else
		{
			memcpy(own, data, size);
			own[size] = 0;
		}
	}
	if (err == MESH_OK)
		root = add_layer(&u, name, own, n);
	st = usd_alloc(&u.mem, 1, sizeof(State));
	if (root && st)
	{
		/* the points are only drawn when there is nothing else */
		for (u.points = 0; u.points < 2 && !m->nt && u.mem.err == MESH_OK; u.points++)
		{
			const Ops o = compose_root(&u, root);
			const UsdValue up = field_of(&o, NULL, "upAxis");
			m->z_up = text_of(&up)[0] == 'Z' || text_of(&up)[0] == 'z';
			identity(st->m);
			m->nv = 0;
			draw_children(&u, &o, "/", st, 0);
		}
	}
	if (err == MESH_OK)
		err = u.mem.err;
	if (err == MESH_OK && !m->nv && (u.external || u.broken))
		err = u.external ? MESH_ERR_EXTERNAL : MESH_ERR_BITSTREAM;
	for (l = u.layers; l; l = l->next)
		free(l->data);
	free(u.zip.e);
	usd_release(&u.mem, start);
	usd_release(&u.keep, start);
	return err;
}
