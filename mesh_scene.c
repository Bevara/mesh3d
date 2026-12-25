/*
 *  Turns a Mesh into the shapes of a scene, for a viewer in which the model is
 *  turned by hand - see mesh3d.h.
 *
 *  The model is centred and scaled to a sphere of MESH_RADIUS, Y up. A shape holds
 *  at most 65535 vertices once its triangles are taken apart, which is how GPAC
 *  draws them: the indices of WebGL 1 have 16 bits, so a large model leaves as
 *  several shapes.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

#define SHAPE_TRIANGLES 21845
#define MAX_TEXTURE 1024
/* Repetitions of a texture, a power of two, and the size of the whole. */
#define MAX_TILES 16
#define MAX_TILED 2048
#define MAX_POINTS 80000

/* The first two are those of mesh_render.c: a main one above the left shoulder
 * and a weak one from the right. The last one is for the back of the model. */
const MeshLight mesh_lights[MESH_LIGHTS] = {
	{{-0.168f, 0.787f, 0.594f}, 0.62f}, {{0.986f, 0.148f, 0.075f}, 0.24f}, {{-0.5f, 0.1f, -0.86f}, 0.38f}};

typedef struct
{
	const Mesh *m;
	double centre[3], scale;
	double extent[3];    /* of the box of the scaled model */
	float *p, *n, *c, *t;
	int *index;
	unsigned int *vertices, *owner;
	unsigned int *local; /* the vertex of the shape, from 1; 0 if it is not in it */
	const MeshTri **list;
	mesh_shape_cb cb;
	void *udta;
} Scene;

static void upright(const Mesh *m, const float *p, double *r)
{
	r[0] = p[0];
	r[1] = m->z_up ? p[2] : p[1];
	r[2] = m->z_up ? -(double)p[1] : p[2];
}

static int place(const Scene *s, const float *p, float *out)
{
	double r[3];
	int k, ok = 1;
	upright(s->m, p, r);
	for (k = 0; k < 3; k++)
	{
		r[k] = (r[k] - s->centre[k]) * s->scale;
		if (!(fabs(r[k]) <= MESH_RADIUS * 1.01))
		{
			ok = 0;
			r[k] = 0;
		}
		out[k] = (float)r[k];
	}
	return ok;
}

static unsigned int power_of_two(unsigned int n)
{
	unsigned int p = 1;
	while (p < n && p < MAX_TEXTURE)
		p *= 2;
	return p;
}

/* How many times the texture of a material is repeated, on each axis, and from
 * where. The compositor does not repeat a texture under WebGL: the picture that is
 * given to it holds the repetitions, up to MAX_TILES. */
typedef struct
{
	double from[2];
	unsigned int count[2];
} Tiles;

static void texture_place(const MeshMaterial *mat, const MeshVertex *v, double *t)
{
	int k;
	for (k = 0; k < 2; k++)
	{
		t[k] = mat->uv[k * 3] * v->t[0] + mat->uv[k * 3 + 1] * v->t[1] + mat->uv[k * 3 + 2];
		if (!(fabs(t[k]) < 1e6))
			t[k] = 0;
	}
}

static void find_tiles(const Mesh *m, unsigned int mat_index, Tiles *tiles)
{
	const MeshMaterial *mat = &m->mat[mat_index];
	double lo[2] = {0, 0}, hi[2] = {1, 1}, t[2];
	size_t i;
	int k, j, first = 1;
	for (i = 0; i < m->nt; i++)
		for (j = 0; j < 3 && m->t[i].mat == mat_index; j++, first = 0)
		{
			texture_place(mat, &m->v[m->t[i].v[j]], t);
			for (k = 0; k < 2; k++)
			{
				if (first || t[k] < lo[k])
					lo[k] = t[k];
				if (first || t[k] > hi[k])
					hi[k] = t[k];
			}
		}
	for (k = 0; k < 2; k++)
	{
		double last = ceil(hi[k] - 0.001);
		tiles->from[k] = mat->wrap[k] == MESH_CLAMP ? 0 : floor(lo[k] + 0.001);
		tiles->count[k] = 1;
		while (mat->wrap[k] != MESH_CLAMP && tiles->count[k] < MAX_TILES && tiles->from[k] + tiles->count[k] < last)
			tiles->count[k] *= 2;
	}
}

/* The texel of the source at the start of texel x of the picture, tiles of size
 * texels each. */
static unsigned int tile_texel(const Tiles *tiles, int axis, MeshWrap mode, unsigned int x, unsigned int size)
{
	unsigned int in = x % size;
	double tile = tiles->from[axis] + x / size;
	return mode == MESH_MIRROR && fmod(fabs(tile), 2) == 1 ? size - 1 - in : in;
}

/* Reduced to a size that any WebGL takes, with the colour of the material in it: in a scene, a texture replaces that colour. */
int mesh_scene_texture(const Mesh *m, unsigned int mat_index, unsigned int *width, unsigned int *height,
                       int *components, unsigned char **pixels)
{
	const MeshMaterial *mat = &m->mat[mat_index];
	const MeshTexture *tex = &m->tex[mat->tex];
	unsigned int w = power_of_two(tex->w), h = power_of_two(tex->h), x, y, k;
	unsigned int comps = mat->alpha != MESH_OPAQUE ? 4 : 3, tw, th;
	unsigned char *o;
	double linear[256];
	Tiles tiles;

	find_tiles(m, mat_index, &tiles);
	while (tiles.count[0] > 1 && w > 1 && w * tiles.count[0] > MAX_TILED)
		w /= 2;
	while (tiles.count[1] > 1 && h > 1 && h * tiles.count[1] > MAX_TILED)
		h /= 2;
	tw = w;
	th = h;
	w *= tiles.count[0];
	h *= tiles.count[1];
	o = malloc((size_t)w * h * comps);
	*pixels = o;
	*width = w;
	*height = h;
	*components = (int)comps;
	if (!o)
		return MESH_ERR_MEMORY;
	for (k = 0; k < 256; k++)
		linear[k] = mesh_srgb8_to_linear((unsigned char)k);
	for (y = 0; y < h; y++)
	{
		/* the first row of the picture of a scene is the bottom one */
		unsigned int row = tile_texel(&tiles, 1, mat->wrap[1], h - 1 - y, th);
		unsigned int y0 = (unsigned int)((unsigned long long)row * tex->h / th);
		unsigned int y1 = (unsigned int)((unsigned long long)(row + 1) * tex->h / th);
		if (y1 <= y0)
			y1 = y0 + 1;
		for (x = 0; x < w; x++, o += comps)
		{
			unsigned int column = tile_texel(&tiles, 0, mat->wrap[0], x, tw);
			unsigned int x0 = (unsigned int)((unsigned long long)column * tex->w / tw);
			unsigned int x1 = (unsigned int)((unsigned long long)(column + 1) * tex->w / tw);
			unsigned int a, b, n = 0;
			double sum[4] = {0, 0, 0, 0};
			if (x1 <= x0)
				x1 = x0 + 1;
			for (b = y0; b < y1; b++)
				for (a = x0; a < x1; a++, n++)
				{
					const unsigned char *px = tex->px + ((size_t)b * tex->w + a) * 4;
					for (k = 0; k < 3; k++)
						sum[k] += linear[px[k]];
					sum[3] += px[3];
				}
			for (k = 0; k < 3; k++)
				o[k] = mesh_linear_to_srgb8(sum[k] / n * mat->color[k]);
			if (comps == 4)
			{
				double v = sum[3] / n / 255 * mat->color[3];
				if (mat->alpha == MESH_MASK)
					v = v >= mat->cutoff;
				o[3] = (unsigned char)(v <= 0 ? 0 : v >= 1 ? 255 : v * 255 + 0.5);
			}
		}
	}
	return MESH_OK;
}

static double light_on(const float *n)
{
	double sum = MESH_AMBIENT;
	int i;
	for (i = 0; i < MESH_LIGHTS; i++)
	{
		const MeshLight *l = &mesh_lights[i];
		double d = n[0] * l->to[0] + n[1] * l->to[1] + n[2] * l->to[2];
		if (d > 0)
			sum += d * l->power;
	}
	return sum;
}

/* The colours of the vertices, with the light in them. GPAC adds the light to
 * the colours of the vertices instead of multiplying them by it, so that a
 * bright model would be white all over: such a shape is drawn without light.
 * Without normals, each triangle gets its own vertices, and one shade. */
static void paint(Scene *s, const MeshMaterial *mat, size_t *nv, size_t ni, int normals)
{
	size_t i;
	int k;
	if (!normals)
	{
		/* from the arrays of the shape to n and c, then back: 3 ni <= capacity */
		for (i = 0; i < ni; i++)
		{
			for (k = 0; k < 3; k++)
				s->n[i * 3 + (size_t)k] = s->p[(size_t)s->index[i] * 3 + (size_t)k];
			s->owner[i] = s->vertices[s->index[i]];
		}
		memcpy(s->p, s->n, ni * 3 * sizeof(float));
		for (i = 0; i < ni; i += 3)
		{
			const float *a = s->p + i * 3, *b = a + 3, *c = a + 6;
			double u[3], v[3], r[3], l;
			int j;
			for (k = 0; k < 3; k++)
			{
				u[k] = b[k] - a[k];
				v[k] = c[k] - a[k];
			}
			r[0] = u[1] * v[2] - u[2] * v[1];
			r[1] = u[2] * v[0] - u[0] * v[2];
			r[2] = u[0] * v[1] - u[1] * v[0];
			l = sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
			for (j = 0; j < 3; j++)
				for (k = 0; k < 3; k++)
					s->n[(i + (size_t)j) * 3 + (size_t)k] = l > 0 ? (float)(r[k] / l) : 0;
		}
		for (i = 0; i < ni; i++)
			s->index[i] = (int)i;
		*nv = ni;
	}
	for (i = 0; i < *nv; i++)
	{
		const MeshVertex *v = &s->m->v[normals ? s->vertices[i] : s->owner[i]];
		double light = mat->unlit ? 1 : light_on(s->n + i * 3);
		for (k = 0; k < 3; k++)
		{
			double c = mesh_linear_to_srgb8(mesh_srgb8_to_linear(v->c[k]) * mat->color[k]) / 255.0 * light;
			s->c[i * 3 + (size_t)k] = (float)(c < 1 ? c : 1);
		}
	}
}

/* The first n triangles of the list, all of the same material. */
static int emit_triangles(Scene *s, size_t n, unsigned int mat_index)
{
	const Mesh *m = s->m;
	const MeshMaterial *mat = &m->mat[mat_index];
	MeshShape shape;
	size_t i, nv = 0, ni = 0;
	int k, normals = 1, tint = 0, textured = mat->tex >= 0;
	Tiles tiles;

	if (textured)
		find_tiles(m, mat_index, &tiles);

	for (i = 0; i < n; i++)
	{
		int ok = 1;
		for (k = 0; k < 3; k++)
		{
			unsigned int v = s->list[i]->v[k];
			const MeshVertex *p = &m->v[v];
			if (!s->local[v])
			{
				double r[3], l;
				ok &= place(s, p->p, s->p + nv * 3);
				upright(m, p->n, r);
				l = sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
				if (!(l > 0 && l < 1e30))
				{
					normals = 0;
					l = 1;
					r[0] = r[1] = r[2] = 0;
				}
				s->n[nv * 3] = (float)(r[0] / l);
				s->n[nv * 3 + 1] = (float)(r[1] / l);
				s->n[nv * 3 + 2] = (float)(r[2] / l);
				if (textured)
				{
					double t[2];
					texture_place(mat, p, t);
					s->t[nv * 2] = (float)((t[0] - tiles.from[0]) / tiles.count[0]);
					s->t[nv * 2 + 1] = (float)(1 - (t[1] - tiles.from[1]) / tiles.count[1]);
				}
				if (p->c[0] != 255 || p->c[1] != 255 || p->c[2] != 255)
					tint = 1;
				s->vertices[nv++] = v;
				s->local[v] = (unsigned int)nv;
			}
			s->index[ni + (size_t)k] = (int)s->local[v] - 1;
		}
		if (ok)
			ni += 3;
	}
	tint = tint && m->colored && !textured;
	for (i = 0; i < nv; i++)
		s->local[s->vertices[i]] = 0;
	if (!ni)
		return MESH_OK;
	if (tint)
		paint(s, mat, &nv, ni, normals);

	memset(&shape, 0, sizeof(shape));
	shape.nv = (unsigned int)nv;
	shape.ni = (unsigned int)ni;
	shape.p = s->p;
	shape.n = normals && !tint ? s->n : NULL;
	shape.c = tint ? s->c : NULL;
	shape.t = textured ? s->t : NULL;
	shape.index = s->index;
	shape.mat = mat_index;
	shape.textured = textured;
	shape.unlit = mat->unlit || tint;
	shape.cull = mat->cull;
	shape.alpha = mat->alpha == MESH_BLEND && !textured ? mat->color[3] : 1;
	for (k = 0; k < 3; k++)
	{
		static const float plain[3] = {0.665f, 0.702f, 0.749f};
		shape.color[k] = textured ? 1 : m->colored ? (float)(mesh_linear_to_srgb8(mat->color[k]) / 255.0) : plain[k];
	}
	return s->cb(s->udta, m, &shape);
}

static int triangles(Scene *s)
{
	const Mesh *m = s->m;
	size_t mat, i, n;
	int pass, err;
	/* what is seen through comes last */
	for (pass = 0; pass < 2; pass++)
		for (mat = 0; mat < m->nmat; mat++)
		{
			if ((m->mat[mat].alpha == MESH_BLEND) != pass)
				continue;
			n = 0;
			for (i = 0; i < m->nt; i++)
			{
				if (m->t[i].mat != mat)
					continue;
				s->list[n++] = &m->t[i];
				if (n == SHAPE_TRIANGLES)
				{
					if ((err = emit_triangles(s, n, (unsigned int)mat)) != MESH_OK)
						return err;
					n = 0;
				}
			}
			if (n && (err = emit_triangles(s, n, (unsigned int)mat)) != MESH_OK)
				return err;
		}
	return MESH_OK;
}

/* A cloud: a small tetrahedron for each point, as WebGL has no agreed size for
 * the points themselves. A very large cloud is thinned out. */
static int points(Scene *s)
{
	static const float corner[4][3] = {{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}};
	static const int face[12] = {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
	const Mesh *m = s->m;
	size_t total = m->nv < MAX_POINTS ? m->nv : MAX_POINTS, i, nv = 0, ni = 0;
	double a = s->extent[0], b = s->extent[1], c = s->extent[2], area, r;
	MeshShape shape;
	int k, j, err;

	area = a * b > a * c ? (a * b > b * c ? a * b : b * c) : (a * c > b * c ? a * c : b * c);
	r = 0.45 * sqrt(area / (double)total);
	r = r < 0.002 * MESH_RADIUS ? 0.002 * MESH_RADIUS : r > 0.012 * MESH_RADIUS ? 0.012 * MESH_RADIUS : r;
	memset(&shape, 0, sizeof(shape));
	shape.p = s->p;
	shape.c = s->c;
	shape.index = s->index;
	shape.unlit = 1;
	shape.cull = 1;
	shape.alpha = 1;
	shape.color[0] = shape.color[1] = shape.color[2] = 1;
	for (i = 0; i <= total; i++)
	{
		if (i == total || ni + 12 > SHAPE_TRIANGLES * 3)
		{
			shape.nv = (unsigned int)nv;
			shape.ni = (unsigned int)ni;
			if (ni && (err = s->cb(s->udta, m, &shape)) != MESH_OK)
				return err;
			nv = ni = 0;
		}
		if (i < total)
		{
			const MeshVertex *v = &m->v[(size_t)((unsigned long long)i * m->nv / total)];
			float p[3], col[3];
			if (!place(s, v->p, p))
				continue;
			for (k = 0; k < 3; k++)
				/* without colours, the height is what tells the points apart */
				col[k] = m->colored ? (float)(v->c[k] / 255.0)
				                    : (float)((0.25 + 0.06 * k) + (0.45 - 0.05 * k) * (s->extent[1] > 0 ? p[1] / s->extent[1] + 0.5 : 0.5));
			for (j = 0; j < 12; j++)
				s->index[ni++] = (int)nv + face[j];
			for (j = 0; j < 4; j++, nv++)
				for (k = 0; k < 3; k++)
				{
					s->p[nv * 3 + (size_t)k] = p[k] + (float)r * corner[j][k];
					s->c[nv * 3 + (size_t)k] = col[k];
				}
		}
	}
	return MESH_OK;
}

int mesh_scene(const Mesh *m, mesh_shape_cb cb, void *udta)
{
	Scene s;
	double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}, r[3], far = 0;
	unsigned char *used = calloc(m->nv ? m->nv : 1, 1);
	size_t i, n = SHAPE_TRIANGLES * 3;
	int k, first = 1, err = MESH_ERR_MEMORY;

	memset(&s, 0, sizeof(s));
	if (!used)
		return MESH_ERR_MEMORY;
	/* the vertices no triangle uses do not count in the framing */
	for (i = 0; i < m->nt; i++)
		for (k = 0; k < 3; k++)
			used[m->t[i].v[k]] = 1;
	for (i = 0; i < m->nv; i++)
	{
		if (m->nt && !used[i])
			continue;
		upright(m, m->v[i].p, r);
		if (!(fabs(r[0]) < 1e30 && fabs(r[1]) < 1e30 && fabs(r[2]) < 1e30))
			continue;
		for (k = 0; k < 3; k++)
		{
			if (first || r[k] < lo[k])
				lo[k] = r[k];
			if (first || r[k] > hi[k])
				hi[k] = r[k];
		}
		first = 0;
	}
	for (k = 0; k < 3; k++)
		s.centre[k] = (lo[k] + hi[k]) / 2;
	for (i = 0; i < m->nv; i++)
	{
		double d = 0;
		if (m->nt && !used[i])
			continue;
		upright(m, m->v[i].p, r);
		if (!(fabs(r[0]) < 1e30 && fabs(r[1]) < 1e30 && fabs(r[2]) < 1e30))
			continue;
		for (k = 0; k < 3; k++)
			d += (r[k] - s.centre[k]) * (r[k] - s.centre[k]);
		if (d > far)
			far = d;
	}
	free(used);
	if (first)
		return MESH_ERR_EMPTY;

	s.m = m;
	s.cb = cb;
	s.udta = udta;
	s.scale = far > 0 ? MESH_RADIUS / sqrt(far) : 1;
	for (k = 0; k < 3; k++)
		s.extent[k] = (hi[k] - lo[k]) * s.scale;
	s.p = malloc(n * 3 * sizeof(float));
	s.n = malloc(n * 3 * sizeof(float));
	s.c = malloc(n * 3 * sizeof(float));
	s.t = malloc(n * 2 * sizeof(float));
	s.index = malloc(n * sizeof(int));
	s.vertices = malloc(n * sizeof(*s.vertices));
	s.owner = malloc(n * sizeof(*s.owner));
	s.local = calloc(m->nv, sizeof(*s.local));
	s.list = malloc(SHAPE_TRIANGLES * sizeof(*s.list));
	if (s.p && s.n && s.c && s.t && s.index && s.vertices && s.owner && s.local && s.list)
		err = m->nt ? triangles(&s) : points(&s);
	free(s.p);
	free(s.n);
	free(s.c);
	free(s.t);
	free(s.index);
	free(s.vertices);
	free(s.owner);
	free(s.local);
	free(s.list);
	return err;
}
