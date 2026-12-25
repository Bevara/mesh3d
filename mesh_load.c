/*
 *  The Mesh structure, and the readers of STL, Wavefront OBJ and PLY - see
 *  mesh3d.h. C library only.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

/* ------------------------------------------------------------------------- */
/* The mesh                                                                  */
/* ------------------------------------------------------------------------- */

int mesh_grow(void **array, size_t *cap, size_t count, size_t more, size_t item)
{
	size_t want, most = (size_t)-1 / 2 / item;
	void *p;
	if (count > most || more > most - count)
		return MESH_ERR_MEMORY;
	want = count + more;
	if (want <= *cap)
		return MESH_OK;
	if (want < *cap + *cap / 2 && *cap + *cap / 2 <= most)
		want = *cap + *cap / 2;
	if (want < 64)
		want = 64;
	p = realloc(*array, want * item);
	if (!p)
		return MESH_ERR_MEMORY;
	*array = p;
	*cap = want;
	return MESH_OK;
}

void mesh_material_default(MeshMaterial *mat)
{
	memset(mat, 0, sizeof(*mat));
	mat->color[0] = mat->color[1] = mat->color[2] = mat->color[3] = 1;
	mat->tex = -1;
	mat->uv[0] = mat->uv[4] = 1;
	mat->cutoff = 0.5f;
}

int mesh_init(Mesh *m)
{
	int err;
	memset(m, 0, sizeof(*m));
	err = mesh_grow((void **)&m->mat, &m->cmat, 0, 1, sizeof(MeshMaterial));
	if (err == MESH_OK)
	{
		mesh_material_default(&m->mat[0]);
		m->nmat = 1;
	}
	return err;
}

void mesh_release(Mesh *m)
{
	size_t i;
	for (i = 0; i < m->ntex; i++)
		free(m->tex[i].px);
	free(m->v);
	free(m->t);
	free(m->mat);
	free(m->tex);
	memset(m, 0, sizeof(*m));
}

int mesh_add_vertices(Mesh *m, size_t n, MeshVertex **out)
{
	size_t i;
	int err;
	/* indices are 32-bit */
	if (n > 0x7FFFFFFF || m->nv > 0x7FFFFFFF - n)
		return MESH_ERR_MEMORY;
	err = mesh_grow((void **)&m->v, &m->cv, m->nv, n, sizeof(MeshVertex));
	if (err != MESH_OK)
		return err;
	*out = m->v + m->nv;
	memset(*out, 0, n * sizeof(MeshVertex));
	for (i = 0; i < n; i++)
		memset((*out)[i].c, 255, 4);
	m->nv += n;
	return MESH_OK;
}

int mesh_add_triangle(Mesh *m, size_t a, size_t b, size_t c, unsigned int mat)
{
	MeshTri *t;
	int err = mesh_grow((void **)&m->t, &m->ct, m->nt, 1, sizeof(MeshTri));
	if (err != MESH_OK)
		return err;
	t = &m->t[m->nt++];
	t->v[0] = (unsigned int)a;
	t->v[1] = (unsigned int)b;
	t->v[2] = (unsigned int)c;
	t->mat = mat;
	return MESH_OK;
}

/* Twice the area of a triangle seen along the axis that q leaves out. */
static double turn(const double *a, const double *b, const double *c)
{
	return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

#define MAX_CORNERS 2000

void mesh_cut_polygon(Mesh *m, size_t from)
{
	const size_t n = m->nt - from + 2;
	MeshTri *t = m->t + from;
	double (*q)[2], normal[3] = {0, 0, 0}, sign;
	unsigned int *at, *cut;
	size_t i, left, made = 0, misses = 0;
	int x, y, concave = 0;

	if (m->nt <= from + 1 || n > MAX_CORNERS)
		return;
	for (i = 0; i < n - 2; i++)
		if (t[i].v[0] >= m->nv || t[i].v[1] >= m->nv || t[i].v[2] >= m->nv)
			return;
	q = malloc(n * sizeof(*q));
	at = malloc(n * sizeof(*at));
	cut = malloc((n - 2) * 3 * sizeof(*cut));
	if (!q || !at || !cut)
		goto done; /* the fan stays */
	for (i = 0; i < n - 2; i++)
	{
		const float *a = m->v[t[i].v[0]].p, *b = m->v[t[i].v[1]].p, *c = m->v[t[i].v[2]].p;
		for (x = 0; x < 3; x++)
		{
			y = (x + 1) % 3;
			normal[(x + 2) % 3] += ((double)b[x] - a[x]) * ((double)c[y] - a[y]) - ((double)b[y] - a[y]) * ((double)c[x] - a[x]);
		}
	}
	x = 0;
	for (i = 1; i < 3; i++)
		if (fabs(normal[i]) > fabs(normal[x]))
			x = (int)i;
	sign = normal[x] < 0 ? -1 : 1;
	y = (x + 2) % 3;
	x = (x + 1) % 3;
	for (i = 0; i < n; i++)
	{
		const float *p;
		at[i] = i == 0 ? t[0].v[0] : i == 1 ? t[0].v[1] : t[i - 2].v[2];
		p = m->v[at[i]].p;
		q[i][0] = p[x];
		q[i][1] = p[y] * sign;
	}
	for (i = 0; i < n && !concave; i++)
		concave = turn(q[i], q[(i + 1) % n], q[(i + 2) % n]) < -1e-6 * fabs(normal[(y + 1) % 3]);
	if (!concave)
		goto done;
	/* ears: corners that turn the right way, with no other one inside */
	for (left = n, i = 0; left > 3 && misses < left; )
	{
		const size_t a = i % left, b = (i + 1) % left, c = (i + 2) % left;
		size_t k;
		int ear = turn(q[a], q[b], q[c]) > 0;
		for (k = 0; k < left && ear; k++)
			if (k != a && k != b && k != c && turn(q[a], q[b], q[k]) > 0 && turn(q[b], q[c], q[k]) > 0 && turn(q[c], q[a], q[k]) > 0)
				ear = 0;
		if (!ear)
		{
			i++;
			misses++;
			continue;
		}
		cut[made * 3] = at[a];
		cut[made * 3 + 1] = at[b];
		cut[made * 3 + 2] = at[c];
		made++;
		misses = 0;
		left--;
		memmove(at + b, at + b + 1, (left - b) * sizeof(*at));
		memmove(q + b, q + b + 1, (left - b) * sizeof(*q));
		if (b < a)
			i = a - 1;
		else
			i = a;
	}
	if (left == 3)
	{
		memcpy(cut + made * 3, at, 3 * sizeof(*cut));
		for (i = 0; i < n - 2; i++)
			memcpy(t[i].v, cut + i * 3, sizeof(t[i].v));
	}
done:
	free(q);
	free(at);
	free(cut);
}

double mesh_srgb8_to_linear(unsigned char c)
{
	double v = c / 255.0;
	return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}

unsigned char mesh_linear_to_srgb8(double v)
{
	if (!(v > 0))
		return 0;
	if (v >= 1)
		return 255;
	v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
	return (unsigned char)(v * 255 + 0.5);
}

/* ------------------------------------------------------------------------- */
/* Text                                                                      */
/* ------------------------------------------------------------------------- */

static int is_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }
static int is_space(char c) { return is_blank(c) || c == '\n'; }

/* strtod needs a terminated string, follows the locale and is slow on the
 * millions of numbers these files hold. */
int mesh_number(const char **p, const char *end, double *v)
{
	const char *s = *p;
	double m = 0, scale = 1;
	int neg = 0, digits = 0, kept = 0, exp10 = 0, e = 0, eneg = 0;
	while (s < end && is_space(*s))
		s++;
	if (s < end && (*s == '-' || *s == '+'))
		neg = *s++ == '-';
	for (; s < end && *s >= '0' && *s <= '9'; s++, digits++)
	{
		if (kept < 18)
		{
			m = m * 10 + (*s - '0');
			if (m > 0)
				kept++;
		}
		else
			exp10++;
	}
	if (s < end && *s == '.')
	{
		s++;
		for (; s < end && *s >= '0' && *s <= '9'; s++, digits++)
			if (kept < 18)
			{
				m = m * 10 + (*s - '0');
				exp10--;
				if (m > 0)
					kept++;
			}
	}
	if (!digits)
		return 0;
	if (s < end && (*s == 'e' || *s == 'E'))
	{
		const char *q = s + 1;
		if (q < end && (*q == '-' || *q == '+'))
			eneg = *q++ == '-';
		if (q < end && *q >= '0' && *q <= '9')
		{
			for (; q < end && *q >= '0' && *q <= '9'; q++)
				if (e < 10000)
					e = e * 10 + (*q - '0');
			exp10 += eneg ? -e : e;
			s = q;
		}
	}
	if (m > 0 && exp10)
	{
		int n = exp10 < 0 ? -exp10 : exp10;
		if (n > 400)
			n = 400;
		while (n >= 22)
		{
			scale *= 1e22;
			n -= 22;
		}
		while (n--)
			scale *= 10;
		m = exp10 < 0 ? m / scale : m * scale;
	}
	*v = neg ? -m : m;
	*p = s;
	return 1;
}

static int word_is(const char *s, const char *end, const char *w)
{
	size_t n = strlen(w);
	return (size_t)(end - s) >= n && memcmp(s, w, n) == 0 && ((size_t)(end - s) == n || is_space(s[n]));
}

static unsigned char clamp8(double v) { return (unsigned char)(!(v > 0) ? 0 : v >= 255 ? 255 : v + 0.5); }

/* ------------------------------------------------------------------------- */
/* STL                                                                       */
/* ------------------------------------------------------------------------- */

static unsigned long le32(const unsigned char *p)
{
	return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static float le_float(const unsigned char *p)
{
	unsigned int v = (unsigned int)le32(p);
	float f;
	memcpy(&f, &v, 4);
	return f;
}

/* The normals of the file are not read: many writers leave them null or wrong,
 * and the renderer has the face's. */
static int stl_binary(Mesh *m, const unsigned char *data, size_t size)
{
	size_t n = le32(data + 80), i;
	const unsigned char *magics = NULL;
	MeshVertex *v;
	int err, k, j;

	if (n > (size - 84) / 50)
		return MESH_ERR_BITSTREAM;
	if (!n)
		return MESH_ERR_EMPTY;
	/* Materialise Magics gives the colour of the object in the header, and
	 * marks the facets that have their own with a zero top bit; VisCAM and
	 * others mark them with a one, and the other way round for red and blue. */
	for (i = 0; i + 10 <= 80; i++)
		if (memcmp(data + i, "COLOR=", 6) == 0)
			magics = data + i + 6;
	err = mesh_add_vertices(m, n * 3, &v);
	if (err == MESH_OK)
		err = mesh_grow((void **)&m->t, &m->ct, m->nt, n, sizeof(MeshTri));
	if (err != MESH_OK)
		return err;
	for (i = 0; i < n; i++, v += 3)
	{
		const unsigned char *f = data + 84 + i * 50;
		unsigned int a = f[48] | (f[49] << 8);
		for (k = 0; k < 3; k++)
		{
			for (j = 0; j < 3; j++)
				v[k].p[j] = le_float(f + 12 + k * 12 + j * 4);
			if (magics ? !(a & 0x8000) : (a & 0x8000) != 0)
			{
				for (j = 0; j < 3; j++)
					v[k].c[magics ? j : 2 - j] = (unsigned char)(((a >> (5 * j)) & 31) * 255 / 31);
				m->colored = 1;
			}
			else if (magics)
			{
				memcpy(v[k].c, magics, 3);
				m->colored = 1;
			}
		}
		mesh_add_triangle(m, i * 3, i * 3 + 1, i * 3 + 2, 0);
	}
	return MESH_OK;
}

static int stl_text(Mesh *m, const char *p, const char *end)
{
	double x[3];
	int corner = 0, k, err;
	while (p < end)
	{
		while (p < end && is_space(*p))
			p++;
		if (word_is(p, end, "vertex") || word_is(p, end, "VERTEX"))
		{
			MeshVertex *v;
			p += 6;
			for (k = 0; k < 3; k++)
				if (!mesh_number(&p, end, &x[k]))
					return MESH_ERR_BITSTREAM;
			err = mesh_add_vertices(m, 1, &v);
			if (err != MESH_OK)
				return err;
			for (k = 0; k < 3; k++)
				v->p[k] = (float)x[k];
			/* a loop of more than three corners is drawn as a fan */
			if (++corner >= 3)
			{
				err = mesh_add_triangle(m, m->nv - (size_t)corner, m->nv - 2, m->nv - 1, 0);
				if (err != MESH_OK)
					return err;
			}
		}
		else
		{
			if (word_is(p, end, "endloop") || word_is(p, end, "ENDLOOP"))
				corner = 0;
			while (p < end && !is_space(*p))
				p++;
		}
	}
	return m->nt ? MESH_OK : MESH_ERR_EMPTY;
}

int mesh_load_stl(Mesh *m, const unsigned char *data, size_t size)
{
	size_t i;
	m->z_up = 1;
	/* "solid" begins a text file, but many binary ones too: the size, when it
	 * fits the number of facets, settles it */
	if (size >= 84 && (size - 84) / 50 == le32(data + 80) && (size - 84) % 50 == 0)
		return stl_binary(m, data, size);
	for (i = 0; i < size && is_space((char)data[i]); i++)
		;
	if (size - i >= 5 && (memcmp(data + i, "solid", 5) == 0 || memcmp(data + i, "SOLID", 5) == 0))
		return stl_text(m, (const char *)data + i, (const char *)data + size);
	if (size < 84)
		return MESH_ERR_BITSTREAM;
	return stl_binary(m, data, size);
}

/* ------------------------------------------------------------------------- */
/* Wavefront OBJ                                                             */
/* ------------------------------------------------------------------------- */

typedef struct
{
	float *v;
	size_t n, cap;       /* floats */
} FloatList;

static int push(FloatList *l, double x)
{
	int err = mesh_grow((void **)&l->v, &l->cap, l->n, 1, sizeof(float));
	if (err == MESH_OK)
		l->v[l->n++] = (float)x;
	return err;
}

/* One index of a face corner, 1-based or counted back from the last element;
 * gives a 0-based one, or -1 without a valid index. */
static long obj_index(const char **p, const char *end, size_t count)
{
	const char *s = *p;
	int neg = 0;
	double i = 0;
	if (s < end && *s == '-')
	{
		neg = 1;
		s++;
	}
	if (s >= end || *s < '0' || *s > '9')
		return -1;
	for (; s < end && *s >= '0' && *s <= '9'; s++)
		if (i < 1e12)
			i = i * 10 + (*s - '0');
	*p = s;
	i = neg ? (double)count - i : i - 1;
	return i >= 0 && i < (double)count ? (long)i : -1;
}

/* Materials are in another file (mtllib), which the page has no way to give:
 * only the colours some writers put after the coordinates are seen. */
int mesh_load_obj(Mesh *m, const unsigned char *data, size_t size)
{
	const char *p = (const char *)data, *end = p + size;
	FloatList pos = {0}, nor = {0};      /* x y z r g b; x y z */
	unsigned int *plain = NULL;          /* position -> vertex without a normal, + 1 */
	size_t cplain = 0, nplain = 0, i;
	int err = MESH_OK, k;

	while (p < end && err == MESH_OK)
	{
		const char *eol, *next, *s;
		while (p < end && is_space(*p))
			p++;
		eol = memchr(p, '\n', (size_t)(end - p));
		if (!eol)
			eol = end;
		next = eol;
		s = p;
		if (word_is(s, eol, "v"))
		{
			double x[7];
			s++;
			for (k = 0; k < 7 && mesh_number(&s, eol, &x[k]); k++)
				;
			if (k < 3)
				err = MESH_ERR_BITSTREAM;
			else
			{
				int j, rgb = k == 6 ? 3 : k == 7 ? 4 : 0;
				for (j = 0; j < 3 && err == MESH_OK; j++)
					err = push(&pos, x[j]);
				for (j = 0; j < 3 && err == MESH_OK; j++)
					err = push(&pos, rgb ? x[rgb + j] : -1);
				if (rgb)
					m->colored = 1;
			}
		}
		else if (word_is(s, eol, "vn"))
		{
			double x[3];
			s += 2;
			for (k = 0; k < 3 && mesh_number(&s, eol, &x[k]); k++)
				;
			for (; k < 3; k++)
				x[k] = 0;
			for (k = 0; k < 3 && err == MESH_OK; k++)
				err = push(&nor, x[k]);
		}
		else if (word_is(s, eol, "f"))
		{
			size_t first = 0, last = 0;
			int corner = 0;
			s++;
			while (err == MESH_OK)
			{
				long iv, in = -1;
				size_t at;
				while (s < eol && is_blank(*s))
					s++;
				/* a backslash continues the line */
				if (s < eol && *s == '\\' && eol < end)
				{
					s = eol + 1;
					eol = memchr(s, '\n', (size_t)(end - s));
					if (!eol)
						eol = end;
					next = eol;
					continue;
				}
				if (s >= eol || *s == '#')
					break;
				iv = obj_index(&s, eol, pos.n / 6);
				if (iv < 0)
				{
					err = MESH_ERR_BITSTREAM;
					break;
				}
				if (s < eol && *s == '/')
				{
					s++;
					obj_index(&s, eol, 0);
					if (s < eol && *s == '/')
					{
						s++;
						in = obj_index(&s, eol, nor.n / 3);
					}
				}
				while (s < eol && !is_blank(*s))
					s++;
				if (nplain < pos.n / 6)
				{
					err = mesh_grow((void **)&plain, &cplain, nplain, pos.n / 6 - nplain, sizeof(*plain));
					if (err != MESH_OK)
						break;
					memset(plain + nplain, 0, (pos.n / 6 - nplain) * sizeof(*plain));
					nplain = pos.n / 6;
				}
				if (in < 0 && plain[iv])
					at = plain[iv] - 1;
				else
				{
					MeshVertex *v;
					const float *q = pos.v + (size_t)iv * 6;
					err = mesh_add_vertices(m, 1, &v);
					if (err != MESH_OK)
						break;
					memcpy(v->p, q, 3 * sizeof(float));
					if (q[3] >= 0)
						for (k = 0; k < 3; k++)
							v->c[k] = clamp8(q[3 + k] * 255.0);
					at = m->nv - 1;
					if (in >= 0)
						memcpy(v->n, nor.v + (size_t)in * 3, 3 * sizeof(float));
					else
						plain[iv] = (unsigned int)at + 1;
				}
				if (!corner)
					first = at;
				else if (corner > 1)
					err = mesh_add_triangle(m, first, last, at, 0);
				last = at;
				corner++;
			}
			if (err == MESH_OK && corner > 3)
				mesh_cut_polygon(m, m->nt - (size_t)(corner - 2));
		}
		p = next;
	}
	if (err == MESH_OK && !m->nt)
	{
		/* no face: the vertices alone, as a cloud */
		MeshVertex *v;
		m->nv = 0;
		if (!pos.n)
			err = MESH_ERR_EMPTY;
		else
			err = mesh_add_vertices(m, pos.n / 6, &v);
		if (err == MESH_OK)
			for (i = 0; i < pos.n / 6; i++)
			{
				memcpy(v[i].p, pos.v + i * 6, 3 * sizeof(float));
				if (pos.v[i * 6 + 3] >= 0)
					for (k = 0; k < 3; k++)
						v[i].c[k] = clamp8(pos.v[i * 6 + 3 + k] * 255.0);
			}
	}
	free(pos.v);
	free(nor.v);
	free(plain);
	return err;
}

/* ------------------------------------------------------------------------- */
/* PLY                                                                       */
/* ------------------------------------------------------------------------- */

typedef enum { PLY_I8, PLY_U8, PLY_I16, PLY_U16, PLY_I32, PLY_U32, PLY_F32, PLY_F64, PLY_NONE } PlyType;

static const unsigned char ply_size[] = {1, 1, 2, 2, 4, 4, 4, 8, 0};

/* what a property is used for */
enum { USE_NOTHING = -1, USE_X, USE_Y, USE_Z, USE_NX, USE_NY, USE_NZ, USE_R, USE_G, USE_B, USE_A,
       USE_SH0, USE_SH1, USE_SH2, USE_INDICES, USE_COUNT };

typedef struct
{
	PlyType type, count;  /* count: type of the length, for a list */
	int use;
} PlyProperty;

#define PLY_MAX_PROPERTIES 256

typedef struct
{
	const unsigned char *p, *end;
	int format;           /* 0 text, 1 little-endian, 2 big-endian */
} PlyReader;

static PlyType ply_type(const char *s, const char *end)
{
	static const struct { const char *name; PlyType type; } names[] = {
		{"char", PLY_I8}, {"int8", PLY_I8}, {"uchar", PLY_U8}, {"uint8", PLY_U8}, {"short", PLY_I16}, {"int16", PLY_I16},
		{"ushort", PLY_U16}, {"uint16", PLY_U16}, {"int", PLY_I32}, {"int32", PLY_I32}, {"uint", PLY_U32},
		{"uint32", PLY_U32}, {"float", PLY_F32}, {"float32", PLY_F32}, {"double", PLY_F64}, {"float64", PLY_F64}};
	size_t i;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (word_is(s, end, names[i].name))
			return names[i].type;
	return PLY_NONE;
}

static int ply_use(const char *s, const char *end)
{
	/* f_dc: the colour of Gaussian splats, drawn here as points */
	static const struct { const char *name; int use; } names[] = {
		{"x", USE_X}, {"y", USE_Y}, {"z", USE_Z}, {"nx", USE_NX}, {"ny", USE_NY}, {"nz", USE_NZ},
		{"red", USE_R}, {"green", USE_G}, {"blue", USE_B}, {"alpha", USE_A},
		{"diffuse_red", USE_R}, {"diffuse_green", USE_G}, {"diffuse_blue", USE_B}, {"r", USE_R}, {"g", USE_G}, {"b", USE_B},
		{"f_dc_0", USE_SH0}, {"f_dc_1", USE_SH1}, {"f_dc_2", USE_SH2},
		{"vertex_indices", USE_INDICES}, {"vertex_index", USE_INDICES}};
	size_t i;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (word_is(s, end, names[i].name))
			return names[i].use;
	return USE_NOTHING;
}

static int ply_value(PlyReader *r, PlyType type, double *v)
{
	unsigned char b[8];
	unsigned int n = ply_size[type], i;
	unsigned int u;
	if (!r->format)
	{
		const char *p = (const char *)r->p;
		if (!mesh_number(&p, (const char *)r->end, v))
		{
			/* nan, inf: a value all the same, that the renderer drops */
			while (p < (const char *)r->end && is_space(*p))
				p++;
			if (p >= (const char *)r->end)
				return 0;
			while (p < (const char *)r->end && !is_space(*p))
				p++;
			*v = HUGE_VAL;
		}
		r->p = (const unsigned char *)p;
		return 1;
	}
	if ((size_t)(r->end - r->p) < n)
		return 0;
	for (i = 0; i < n; i++)
		b[i] = r->format == 1 ? r->p[i] : r->p[n - 1 - i];
	r->p += n;
	u = n >= 4 ? (unsigned int)le32(b) : n == 2 ? (unsigned int)(b[0] | (b[1] << 8)) : b[0];
	switch (type)
	{
	case PLY_I8: *v = (signed char)b[0]; break;
	case PLY_I16: *v = (short)(unsigned short)u; break;
	case PLY_I32: *v = (int)u; break;
	case PLY_F32: *v = le_float(b); break;
	case PLY_F64:
	{
		unsigned long long d = (unsigned long long)u | ((unsigned long long)le32(b + 4) << 32);
		double x;
		memcpy(&x, &d, 8);
		*v = x;
		break;
	}
	default: *v = u; break;
	}
	return 1;
}

/* One element of the file: "vertex", "face", or another that is stepped over. */
static int ply_element(Mesh *m, PlyReader *r, int kind, double count, const PlyProperty *props, int nprops)
{
	double i, len, v, j, value[USE_COUNT];
	MeshVertex *vx = NULL;
	size_t nv = m->nv;
	int k, u, err, has_rgb = 0, has_sh = 0;
	PlyType rgb_type = PLY_U8;

	/* nothing to read, however many the header announces */
	if (!nprops)
		return kind == 1 && count >= 1 ? MESH_ERR_BITSTREAM : MESH_OK;
	if (kind == 1)
	{
		size_t least = 0;
		for (k = 0; k < nprops; k++)
		{
			least += r->format ? ply_size[props[k].count != PLY_NONE ? props[k].count : props[k].type] : 2;
			if (props[k].use == USE_R)
			{
				has_rgb = 1;
				rgb_type = props[k].type;
			}
			if (props[k].use == USE_SH0)
				has_sh = 1;
		}
		/* the count comes from the header: no allocation the file cannot fill */
		if (!least || count > (double)(size_t)(r->end - r->p + 1) / (double)least)
			return MESH_ERR_BITSTREAM;
		if (count < 1)
			return MESH_OK;
		err = mesh_add_vertices(m, (size_t)count, &vx);
		if (err != MESH_OK)
			return err;
		if (has_rgb || has_sh)
			m->colored = 1;
	}
	for (i = 0; i < count; i++)
	{
		if (kind == 1)
			for (k = 0; k < USE_COUNT; k++)
				value[k] = 0;
		for (k = 0; k < nprops; k++)
		{
			if (props[k].count == PLY_NONE)
			{
				if (!ply_value(r, props[k].type, &v))
					return MESH_ERR_BITSTREAM;
				if (kind == 1 && props[k].use != USE_NOTHING)
					value[props[k].use] = v;
				continue;
			}
			if (!ply_value(r, props[k].count, &len) || !(len >= 0))
				return MESH_ERR_BITSTREAM;
			{
				size_t first = 0, last = 0;
				int valid = 1;
				for (j = 0; j < len; j++)
				{
					if (!ply_value(r, props[k].type, &v))
						return MESH_ERR_BITSTREAM;
					if (kind != 2 || props[k].use != USE_INDICES)
						continue;
					if (!(v >= 0 && v < (double)nv))
						valid = 0;
					if (!valid)
						continue;
					if (j == 0)
						first = (size_t)v;
					else if (j > 1)
					{
						err = mesh_add_triangle(m, first, last, (size_t)v, 0);
						if (err != MESH_OK)
							return err;
					}
					last = (size_t)v;
				}
				if (valid && len > 3 && kind == 2 && props[k].use == USE_INDICES)
					mesh_cut_polygon(m, m->nt - (size_t)(len - 2));
			}
		}
		if (kind != 1)
			continue;
		for (u = 0; u < 3; u++)
		{
			vx->p[u] = (float)value[USE_X + u];
			vx->n[u] = (float)value[USE_NX + u];
			if (has_rgb)
				vx->c[u] = clamp8(rgb_type >= PLY_F32 ? value[USE_R + u] * 255
				                  : rgb_type == PLY_U16 ? value[USE_R + u] / 257 : value[USE_R + u]);
			else if (has_sh)
				vx->c[u] = clamp8((0.5 + 0.28209479177387814 * value[USE_SH0 + u]) * 255);
		}
		vx++;
	}
	return MESH_OK;
}

int mesh_load_ply(Mesh *m, const unsigned char *data, size_t size)
{
	const char *p = (const char *)data, *end = p + size, *header_end = NULL, *s;
	PlyReader r;
	PlyProperty *props;
	int nprops = 0, kind = 0, open = 0, err = MESH_OK, pass;
	double count = 0;

	if (size < 4 || memcmp(p, "ply", 3) != 0 || !is_space(p[3]))
		return MESH_ERR_BITSTREAM;
	r.format = -1;
	r.p = r.end = data + size;
	props = malloc(PLY_MAX_PROPERTIES * sizeof(*props));
	if (!props)
		return MESH_ERR_MEMORY;
	/* the first pass finds the end of the header and the format, the second
	 * reads each element as soon as the header has described it */
	for (pass = 0; pass < 2 && err == MESH_OK; pass++)
	{
		s = p;
		while (s < end && err == MESH_OK)
		{
			const char *eol = memchr(s, '\n', (size_t)(end - s)), *cr = memchr(s, '\r', (size_t)((eol ? eol : end) - s));
			const char *next;
			int last;
			/* lines of old Mac files end with a carriage return alone */
			if (cr && (!eol || cr + 1 < eol))
				eol = cr;
			if (!eol)
				eol = end;
			next = eol < end ? eol + 1 : end;
			while (s < eol && is_space(*s))
				s++;
			last = word_is(s, eol, "end_header");
			if (!pass)
			{
				if (word_is(s, eol, "format"))
				{
					s += 6;
					while (s < eol && is_space(*s))
						s++;
					r.format = word_is(s, eol, "ascii") ? 0 : word_is(s, eol, "binary_little_endian") ? 1
					         : word_is(s, eol, "binary_big_endian") ? 2 : -1;
				}
				if (last)
				{
					header_end = next;
					break;
				}
				s = next;
				continue;
			}
			if (last || word_is(s, eol, "element"))
			{
				if (open)
					err = ply_element(m, &r, kind, count, props, nprops);
				if (last || err != MESH_OK)
					break;
				open = 1;
				nprops = 0;
				s += 7;
				while (s < eol && is_space(*s))
					s++;
				kind = word_is(s, eol, "vertex") ? 1 : word_is(s, eol, "face") || word_is(s, eol, "tristrips") ? 2 : 0;
				if (word_is(s, eol, "tristrips"))
					err = MESH_ERR_VARIANT;
				while (s < eol && !is_space(*s))
					s++;
				if (err == MESH_OK && (!mesh_number(&s, eol, &count) || count < 0))
					err = MESH_ERR_BITSTREAM;
			}
			else if (word_is(s, eol, "property"))
			{
				PlyProperty *q = &props[nprops];
				if (nprops >= PLY_MAX_PROPERTIES)
				{
					err = MESH_ERR_VARIANT;
					break;
				}
				q->count = PLY_NONE;
				s += 8;
				while (s < eol && is_space(*s))
					s++;
				if (word_is(s, eol, "list"))
				{
					s += 4;
					while (s < eol && is_space(*s))
						s++;
					q->count = ply_type(s, eol);
					if (q->count == PLY_NONE)
						err = MESH_ERR_BITSTREAM;
					while (s < eol && !is_space(*s))
						s++;
					while (s < eol && is_space(*s))
						s++;
				}
				q->type = ply_type(s, eol);
				if (q->type == PLY_NONE)
					err = MESH_ERR_BITSTREAM;
				while (s < eol && !is_space(*s))
					s++;
				while (s < eol && is_space(*s))
					s++;
				q->use = ply_use(s, eol);
				/* a list is only used for the indices, and the reverse */
				if ((q->count != PLY_NONE) != (q->use == USE_INDICES))
					q->use = USE_NOTHING;
				nprops++;
			}
			s = next;
		}
		if (!pass)
		{
			if (!header_end || r.format < 0)
				err = MESH_ERR_BITSTREAM;
			r.p = (const unsigned char *)header_end;
		}
	}
	free(props);
	if (err == MESH_OK && !m->nv)
		err = MESH_ERR_EMPTY;
	return err;
}
