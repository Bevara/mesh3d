/*
 *  The Mesh structure and what its readers share - see mesh.h. C library only.
 *  The same file is in each of the filters that read 3D models.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh.h"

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

