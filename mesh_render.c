/*
 *  Draws a Mesh in software, from one fixed point of view - see mesh3d.h.
 *
 *  The projection is parallel, from the front, 30 degrees to the right and 25
 *  above, and the model fills the picture. Each pixel is the mean, in linear
 *  light, of 2 x 2 samples. Triangles are rasterised on whole numbers (1/256 of
 *  a sample), so that two neighbours never leave a gap nor overlap.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

#define SS 2             /* samples per pixel, each way */
#define SUB 256          /* steps per sample */
#define MARGIN 0.05      /* of the picture, on each side */

/* the axes of the view, in a space where Y is up: right, up, towards the eye */
static const double axes[3][3] = {
	{0.8660254037844387, 0, -0.5},
	{-0.21130913087034972, 0.90630778703665, -0.36599815077066683},
	{0.45315389351832497, 0.42261826174069944, 0.7848855672213958}};

/* what an object without colours is made of, and what is behind it */
static const double plain[3] = {0.40, 0.45, 0.52};
#define BACKGROUND 1.0

typedef struct { double x, y, z; int ok; } Projected;

typedef struct
{
	unsigned int w, h, levels;
	unsigned char *px[16];
} Mip;

typedef struct
{
	const Mesh *m;
	Projected *q;
	Mip *mip;
	unsigned int w, h;   /* in samples */
	float *z;
	unsigned short *px;  /* linear light, 3 per sample */
	double linear[256];
	unsigned short linear16[256];
	unsigned char *srgb;  /* of 65536 values of linear light */
	double pixel;        /* model units per sample */
} View;

static double dot(const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static int unit(double *n)
{
	double l = sqrt(dot(n, n));
	if (!(l > 0) || l > 1e300)
		return 0;
	n[0] /= l;
	n[1] /= l;
	n[2] /= l;
	return 1;
}

/* To the axes of the view. */
static void turn(const Mesh *m, const float *p, double *r)
{
	double x = p[0], y = m->z_up ? p[2] : p[1], z = m->z_up ? -(double)p[1] : p[2];
	int i;
	for (i = 0; i < 3; i++)
		r[i] = axes[i][0] * x + axes[i][1] * y + axes[i][2] * z;
}

/* A main light above the left shoulder, a weak one from the right, and the sky
 * brighter than the ground. n is towards the eye. */
static double shade(const double *n)
{
	static const double key[3] = {-0.442566439052653, 0.5310797268631836, 0.7225574515145357};
	static const double fill[3] = {0.8165327770970078, -0.10206659713712597, 0.5682047462623803};
	double k = dot(n, key), f = dot(n, fill), s = 0.2 + 0.08 * n[1];
	if (k > 0)
		s += 0.68 * k;
	if (f > 0)
		s += 0.12 * f;
	return s;
}

/* ------------------------------------------------------------------------- */
/* Textures                                                                  */
/* ------------------------------------------------------------------------- */

static int build_mip(View *view, const MeshTexture *t, Mip *p)
{
	unsigned int w = t->w, h = t->h, x, y, k;
	p->w = w;
	p->h = h;
	p->px[0] = t->px;
	p->levels = 1;
	while ((w > 1 || h > 1) && p->levels < 16)
	{
		unsigned int nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
		const unsigned char *s = p->px[p->levels - 1];
		unsigned char *d = malloc((size_t)nw * nh * 4);
		if (!d)
			return MESH_ERR_MEMORY;
		p->px[p->levels++] = d;
		for (y = 0; y < nh; y++)
			for (x = 0; x < nw; x++, d += 4)
			{
				const unsigned char *a = s + ((size_t)y * 2 * w + x * 2) * 4;
				const unsigned char *b = a + (w > 1 ? 4 : 0), *c = a + (h > 1 ? (size_t)w * 4 : 0), *e = c + (b - a);
				for (k = 0; k < 3; k++)
					d[k] = view->srgb[((unsigned int)view->linear16[a[k]] + view->linear16[b[k]] + view->linear16[c[k]] + view->linear16[e[k]] + 2) / 4];
				d[3] = (unsigned char)((a[3] + b[3] + c[3] + e[3] + 2) / 4);
			}
		w = nw;
		h = nh;
	}
	return MESH_OK;
}

static unsigned int wrap(double i, unsigned int n, MeshWrap mode)
{
	double r;
	if (mode == MESH_CLAMP)
		return i < 0 ? 0 : i >= n ? n - 1 : (unsigned int)i;
	if (mode == MESH_MIRROR)
	{
		r = i - floor(i / (2.0 * n)) * 2.0 * n;
		if (r >= n)
			r = 2.0 * n - 1 - r;
	}
	else
		r = i - floor(i / n) * n;
	return r < 0 ? 0 : r >= n ? n - 1 : (unsigned int)r;
}

/* Four texels of one level, weighted; adds weight x colour to c. */
static void sample_level(const View *view, const Mip *p, unsigned int level, const MeshMaterial *mat, double u, double v,
                         double weight, double *c)
{
	unsigned int w = p->w >> level, h = p->h >> level, k, i;
	double x, y, fx, fy;
	if (!w)
		w = 1;
	if (!h)
		h = 1;
	x = u * w - 0.5;
	y = v * h - 0.5;
	fx = floor(x);
	fy = floor(y);
	for (i = 0; i < 4; i++)
	{
		unsigned int tx = wrap(fx + (i & 1), w, mat->wrap[0]), ty = wrap(fy + (i >> 1), h, mat->wrap[1]);
		const unsigned char *s = p->px[level] + ((size_t)ty * w + tx) * 4;
		double q = weight * (i & 1 ? x - fx : 1 - (x - fx)) * (i >> 1 ? y - fy : 1 - (y - fy));
		for (k = 0; k < 3; k++)
			c[k] += q * view->linear[s[k]];
		c[3] += q * s[3] / 255.0;
	}
}

/* The level where one sample of the picture is about one texel. */
static double level_of(const Mip *p, const double *dx, const double *dy)
{
	double ax = dx[0] * p->w, ay = dx[1] * p->h, bx = dy[0] * p->w, by = dy[1] * p->h, level = 0;
	double r = sqrt(ax * ax + ay * ay), s = sqrt(bx * bx + by * by);
	if (s > r)
		r = s;
	if (!(r > 1))
		return 0;
	while (r >= 2 && level < 15)
	{
		r /= 2;
		level += 1;
	}
	return level + (r < 2 ? r - 1 : 0);   /* within 0.09 of the logarithm */
}

/* ------------------------------------------------------------------------- */
/* Triangles and points                                                      */
/* ------------------------------------------------------------------------- */

static void put(View *view, size_t at, const double *c, double a)
{
	unsigned short *d = view->px + at * 3;
	int k;
	for (k = 0; k < 3; k++)
	{
		double v = c[k];
		v = v < 0 ? 0 : v > 1 ? 1 : v;
		d[k] = (unsigned short)(a >= 1 ? v * 65535 + 0.5 : v * a * 65535 + d[k] * (1 - a) + 0.5);
	}
}

static long long min3(long long a, long long b, long long c) { a = a < b ? a : b; return a < c ? a : c; }
static long long max3(long long a, long long b, long long c) { a = a > b ? a : b; return a > c ? a : c; }

/* A sample on an edge belongs to the triangle on one side of it only. */
static int owns(long long dx, long long dy) { return dy > 0 || (dy == 0 && dx < 0); }

static void draw_triangle(View *view, const MeshTri *tri)
{
	const Mesh *m = view->m;
	const MeshMaterial *mat = &m->mat[tri->mat];
	const Projected *p[3];
	const MeshVertex *v[3];
	long long x[3], y[3], area, x0, x1, y0, y1, sx, sy, bias[3];
	double g[3], n[3][3], uv[3][2], vc[3][4], flat = 0, level = 0;
	int k, j, smooth = 1, varied = 0;

	for (k = 0; k < 3; k++)
	{
		v[k] = &m->v[tri->v[k]];
		p[k] = &view->q[tri->v[k]];
		if (!p[k]->ok)
			return;
		x[k] = (long long)floor(p[k]->x * SUB + 0.5);
		y[k] = (long long)floor(p[k]->y * SUB + 0.5);
	}
	/* y goes down: a front face, counterclockwise in the file, is negative */
	area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
	if (!area || (mat->cull && area > 0))
		return;
	{
		double a[3], b[3];
		a[0] = p[1]->x - p[0]->x;
		a[1] = -(p[1]->y - p[0]->y);
		a[2] = p[1]->z - p[0]->z;
		b[0] = p[2]->x - p[0]->x;
		b[1] = -(p[2]->y - p[0]->y);
		b[2] = p[2]->z - p[0]->z;
		g[0] = a[1] * b[2] - a[2] * b[1];
		g[1] = a[2] * b[0] - a[0] * b[2];
		g[2] = a[0] * b[1] - a[1] * b[0];
		if (g[2] < 0)
			for (k = 0; k < 3; k++)
				g[k] = -g[k];
		if (!unit(g))
			return;
	}
	if (area < 0)
	{
		const Projected *tp = p[1];
		const MeshVertex *tv = v[1];
		long long t = x[1];
		p[1] = p[2];
		p[2] = tp;
		v[1] = v[2];
		v[2] = tv;
		x[1] = x[2];
		x[2] = t;
		t = y[1];
		y[1] = y[2];
		y[2] = t;
		area = -area;
	}
	for (k = 0; k < 3; k++)
	{
		turn(m, v[k]->n, n[k]);
		/* the side that is seen, whatever way the file turns its normals */
		if (!unit(n[k]))
			smooth = 0;
		else if (dot(n[k], g) < 0)
			for (j = 0; j < 3; j++)
				n[k][j] = -n[k][j];
		for (j = 0; j < 3; j++)
			vc[k][j] = m->colored ? view->linear[v[k]->c[j]] * mat->color[j] : plain[j];
		vc[k][3] = v[k]->c[3] / 255.0 * mat->color[3];
		uv[k][0] = mat->uv[0] * v[k]->t[0] + mat->uv[1] * v[k]->t[1] + mat->uv[2];
		uv[k][1] = mat->uv[3] * v[k]->t[0] + mat->uv[4] * v[k]->t[1] + mat->uv[5];
		if (!(fabs(uv[k][0]) < 1e6) || !(fabs(uv[k][1]) < 1e6))
			uv[k][0] = uv[k][1] = 0;
		if (memcmp(v[k]->c, v[0]->c, 4) != 0)
			varied = 1;
	}
	if (!smooth)
		flat = shade(g);
	if (mat->tex >= 0)
	{
		double dx[2], dy[2];
		for (j = 0; j < 2; j++)
		{
			double a = uv[1][j] - uv[0][j], b = uv[2][j] - uv[0][j];
			dx[j] = (a * (double)(y[2] - y[0]) - b * (double)(y[1] - y[0])) * SUB / (double)area;
			dy[j] = (b * (double)(x[1] - x[0]) - a * (double)(x[2] - x[0])) * SUB / (double)area;
		}
		level = level_of(&view->mip[mat->tex], dx, dy);
	}
	/* edge k is opposite corner k */
	for (k = 0; k < 3; k++)
	{
		int a = (k + 1) % 3, b = (k + 2) % 3;
		bias[k] = owns(x[b] - x[a], y[b] - y[a]) ? 0 : -1;
	}
	x0 = min3(x[0], x[1], x[2]) / SUB;
	x1 = max3(x[0], x[1], x[2]) / SUB;
	y0 = min3(y[0], y[1], y[2]) / SUB;
	y1 = max3(y[0], y[1], y[2]) / SUB;
	if (x1 >= view->w)
		x1 = view->w - 1;
	if (y1 >= view->h)
		y1 = view->h - 1;
	for (sy = y0; sy <= y1; sy++)
	{
		long long cy = sy * SUB + SUB / 2;
		for (sx = x0; sx <= x1; sx++)
		{
			long long cx = sx * SUB + SUB / 2, e[3];
			double w[3], z, c[4], s;
			size_t at;
			for (k = 0; k < 3; k++)
			{
				int a = (k + 1) % 3, b = (k + 2) % 3;
				e[k] = (x[b] - x[a]) * (cy - y[a]) - (y[b] - y[a]) * (cx - x[a]);
				if (e[k] + bias[k] < 0)
					break;
			}
			if (k < 3)
				continue;
			for (k = 0; k < 3; k++)
				w[k] = (double)e[k] / (double)area;
			z = w[0] * p[0]->z + w[1] * p[1]->z + w[2] * p[2]->z;
			at = (size_t)sy * view->w + (size_t)sx;
			if (!((float)z > view->z[at]))
				continue;
			for (j = 0; j < 4; j++)
				c[j] = varied ? w[0] * vc[0][j] + w[1] * vc[1][j] + w[2] * vc[2][j] : vc[0][j];
			if (mat->tex >= 0)
			{
				const Mip *mip = &view->mip[mat->tex];
				double t[4] = {0, 0, 0, 0}, f = level - floor(level);
				double u = w[0] * uv[0][0] + w[1] * uv[1][0] + w[2] * uv[2][0];
				double q = w[0] * uv[0][1] + w[1] * uv[1][1] + w[2] * uv[2][1];
				unsigned int l = (unsigned int)level;
				if (l + 1 >= mip->levels)
				{
					l = mip->levels - 1;
					f = 0;
				}
				sample_level(view, mip, l, mat, u, q, 1 - f, t);
				if (f > 0)
					sample_level(view, mip, l + 1, mat, u, q, f, t);
				for (j = 0; j < 4; j++)
					c[j] *= t[j];
			}
			if (mat->alpha == MESH_MASK && c[3] < mat->cutoff)
				continue;
			if (mat->unlit)
				s = 1;
			else if (smooth)
			{
				double i[3];
				for (j = 0; j < 3; j++)
					i[j] = w[0] * n[0][j] + w[1] * n[1][j] + w[2] * n[2][j];
				s = unit(i) ? shade(i) : shade(g);
			}
			else
				s = flat;
			for (j = 0; j < 3; j++)
				c[j] *= s;
			if (mat->alpha == MESH_BLEND)
				put(view, at, c, c[3] < 0 ? 0 : c[3]);
			else
			{
				put(view, at, c, 1);
				view->z[at] = (float)z;
			}
		}
	}
}

/* A cloud: a square for each point, as large as it takes to cover the picture
 * once if they were spread over it. */
static void draw_points(View *view, double zmin, double zmax)
{
	const Mesh *m = view->m;
	size_t i, n = 0;
	double r;
	for (i = 0; i < m->nv; i++)
		n += view->q[i].ok != 0;
	r = sqrt((double)view->w * view->h / (double)(n ? n : 1)) / 2;
	r = r < 0.5 * SS ? 0.5 * SS : r > 3 * SS ? 3 * SS : r;
	for (i = 0; i < m->nv; i++)
	{
		const Projected *p = &view->q[i];
		double c[3], nn[3], s;
		long x, y, x0, x1, y0, y1;
		int j;
		if (!p->ok)
			continue;
		turn(m, m->v[i].n, nn);
		if (unit(nn))
		{
			if (nn[2] < 0)
				for (j = 0; j < 3; j++)
					nn[j] = -nn[j];
			s = shade(nn);
		}
		else  /* without light nor colour, the depth is all there is to see */
			s = m->colored ? 1 : 0.35 + 0.65 * (zmax > zmin ? (p->z - zmin) / (zmax - zmin) : 1);
		for (j = 0; j < 3; j++)
			c[j] = s * (m->colored ? view->linear[m->v[i].c[j]] : plain[j]);
		x0 = (long)ceil(p->x - r - 0.5);
		x1 = (long)ceil(p->x + r - 0.5);
		y0 = (long)ceil(p->y - r - 0.5);
		y1 = (long)ceil(p->y + r - 0.5);
		for (y = y0 < 0 ? 0 : y0; y < y1 && y < (long)view->h; y++)
			for (x = x0 < 0 ? 0 : x0; x < x1 && x < (long)view->w; x++)
			{
				size_t at = (size_t)y * view->w + (size_t)x;
				if ((float)p->z > view->z[at])
				{
					view->z[at] = (float)p->z;
					put(view, at, c, 1);
				}
			}
	}
}

typedef struct { double z; size_t t; } Order;

static int farther(const Order *a, const Order *b) { return a->z < b->z || (a->z == b->z && a->t < b->t); }

/* Heap sort: no solver exports qsort for certain, and the order is stable. */
static void sort(Order *o, size_t n)
{
	size_t i, end;
	for (i = n / 2, end = n; end > 1;)
	{
		size_t root, child;
		Order t;
		if (i)
			i--;
		else
		{
			end--;
			t = o[0];
			o[0] = o[end];
			o[end] = t;
		}
		for (root = i; (child = root * 2 + 1) < end; root = child)
		{
			if (child + 1 < end && farther(&o[child], &o[child + 1]))
				child++;
			if (!farther(&o[root], &o[child]))
				break;
			t = o[root];
			o[root] = o[child];
			o[child] = t;
		}
	}
}

int mesh_render(const Mesh *m, unsigned int width, unsigned int height, unsigned char *rgb)
{
	View view;
	double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}, scale, sw, sh;
	size_t i, n, blended = 0;
	unsigned int x, y;
	unsigned char *used = NULL;
	Order *order = NULL;
	int err = MESH_ERR_MEMORY, k, first = 1;

	memset(&view, 0, sizeof(view));
	view.m = m;
	view.w = width * SS;
	view.h = height * SS;
	n = (size_t)view.w * view.h;
	for (k = 0; k < 256; k++)
	{
		view.linear[k] = mesh_srgb8_to_linear((unsigned char)k);
		view.linear16[k] = (unsigned short)(view.linear[k] * 65535 + 0.5);
	}
	view.srgb = malloc(65536);
	view.q = malloc((m->nv ? m->nv : 1) * sizeof(*view.q));
	view.z = malloc(n * sizeof(*view.z));
	view.px = malloc(n * 3 * sizeof(*view.px));
	view.mip = calloc(m->ntex ? m->ntex : 1, sizeof(*view.mip));
	used = calloc(m->nv ? m->nv : 1, 1);
	if (!view.q || !view.z || !view.px || !view.mip || !view.srgb || !used)
		goto done;
	for (k = 0; k < 65536; k++)
		view.srgb[k] = mesh_linear_to_srgb8(k / 65535.0);
	for (i = 0; i < m->ntex; i++)
		if (build_mip(&view, &m->tex[i], &view.mip[i]) != MESH_OK)
			goto done;
	for (i = 0; i < n; i++)
		view.z[i] = -HUGE_VALF;
	for (i = 0; i < n * 3; i++)
		view.px[i] = (unsigned short)(BACKGROUND * 65535 + 0.5);

	/* the vertices no triangle uses do not count in the framing */
	for (i = 0; i < m->nt; i++)
		for (k = 0; k < 3; k++)
			used[m->t[i].v[k]] = 1;
	for (i = 0; i < m->nv; i++)
	{
		double r[3];
		Projected *q = &view.q[i];
		turn(m, m->v[i].p, r);
		q->ok = (used[i] || !m->nt) && fabs(r[0]) < 1e30 && fabs(r[1]) < 1e30 && fabs(r[2]) < 1e30;
		if (!q->ok)
			continue;
		q->x = r[0];
		q->y = r[1];
		q->z = r[2];
		for (k = 0; k < 3; k++)
		{
			if (first || r[k] < lo[k])
				lo[k] = r[k];
			if (first || r[k] > hi[k])
				hi[k] = r[k];
		}
		first = 0;
	}
	if (first)
	{
		err = MESH_ERR_EMPTY;
		goto done;
	}
	sw = hi[0] - lo[0];
	sh = hi[1] - lo[1];
	scale = sw * view.h > sh * view.w ? view.w * (1 - 2 * MARGIN) / sw : sh > 0 ? view.h * (1 - 2 * MARGIN) / sh : 1;
	for (i = 0; i < m->nv; i++)
	{
		Projected *q = &view.q[i];
		if (!q->ok)
			continue;
		q->x = (q->x - (lo[0] + hi[0]) / 2) * scale + view.w / 2.0;
		q->y = ((lo[1] + hi[1]) / 2 - q->y) * scale + view.h / 2.0;
		q->z = (q->z - (lo[2] + hi[2]) / 2) * scale;
	}
	if (!m->nt)
		draw_points(&view, (lo[2] - hi[2]) / 2 * scale, (hi[2] - lo[2]) / 2 * scale);
	for (i = 0; i < m->nt; i++)
		if (m->mat[m->t[i].mat].alpha == MESH_BLEND)
			blended++;
		else
			draw_triangle(&view, &m->t[i]);
	if (blended)
	{
		/* what is seen through comes last, from the back to the front */
		order = malloc(blended * sizeof(*order));
		if (!order)
			goto done;
		blended = 0;
		for (i = 0; i < m->nt; i++)
		{
			const MeshTri *t = &m->t[i];
			if (m->mat[t->mat].alpha != MESH_BLEND || !view.q[t->v[0]].ok || !view.q[t->v[1]].ok || !view.q[t->v[2]].ok)
				continue;
			order[blended].z = view.q[t->v[0]].z + view.q[t->v[1]].z + view.q[t->v[2]].z;
			order[blended++].t = i;
		}
		sort(order, blended);
		for (i = 0; i < blended; i++)
			draw_triangle(&view, &m->t[order[i].t]);
	}
	for (y = 0; y < height; y++)
		for (x = 0; x < width; x++)
			for (k = 0; k < 3; k++)
			{
				unsigned long sum = 0;
				unsigned int a, b;
				for (b = 0; b < SS; b++)
					for (a = 0; a < SS; a++)
						sum += view.px[((size_t)(y * SS + b) * view.w + x * SS + a) * 3 + (size_t)k];
				*rgb++ = view.srgb[(sum + SS * SS / 2) / (SS * SS)];
			}
	err = MESH_OK;
done:
	for (i = 0; view.mip && i < m->ntex; i++)
		for (x = 1; x < view.mip[i].levels; x++)
			free(view.mip[i].px[x]);
	free(view.mip);
	free(view.srgb);
	free(view.q);
	free(view.z);
	free(view.px);
	free(used);
	free(order);
	return err;
}

/* ------------------------------------------------------------------------- */
/* Entry points                                                              */
/* ------------------------------------------------------------------------- */

int mesh_format_from_ext(const char *ext, MeshFormat *format)
{
	static const struct { const char *ext; MeshFormat format; } known[] = {
		{"stl", MESH_STL}, {"obj", MESH_OBJ}, {"ply", MESH_PLY}, {"glb", MESH_GLTF}, {"gltf", MESH_GLTF}, {"3mf", MESH_3MF}, {"fbx", MESH_FBX},
		{"las", MESH_LAS}, {"laz", MESH_LAS}, {"e57", MESH_E57}, {"usdz", MESH_USD}, {"usdc", MESH_USD}, {"usda", MESH_USD}, {"usd", MESH_USD},
		{"cif", MESH_CIF}, {"mmcif", MESH_CIF}};
	size_t i, k;
	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
	{
		for (k = 0; ext[k] && (ext[k] >= 'A' && ext[k] <= 'Z' ? ext[k] + 32 : ext[k]) == known[i].ext[k]; k++)
			;
		if (!ext[k] && !known[i].ext[k])
		{
			*format = known[i].format;
			return 1;
		}
	}
	return 0;
}

int mesh_load(Mesh *m, MeshFormat format, const unsigned char *data, size_t size)
{
	int err = mesh_init(m);
	if (err != MESH_OK)
		return err;
	switch (format)
	{
	case MESH_STL: return mesh_load_stl(m, data, size);
	case MESH_OBJ: return mesh_load_obj(m, data, size);
	case MESH_PLY: return mesh_load_ply(m, data, size);
	case MESH_GLTF: return mesh_load_gltf(m, data, size);
	case MESH_3MF: return mesh_load_3mf(m, data, size);
	case MESH_FBX: return mesh_load_fbx(m, data, size);
	case MESH_LAS: return mesh_load_las(m, data, size);
	case MESH_E57: return mesh_load_e57(m, data, size);
	case MESH_USD: return mesh_load_usd(m, data, size);
	case MESH_CIF: return mesh_load_cif(m, data, size);
	default: return MESH_ERR_VARIANT;
	}
}

int mesh_draw_file(MeshFormat format, const unsigned char *data, size_t size,
                   unsigned int width, unsigned int height, unsigned char *rgb)
{
	Mesh m;
	int err = mesh_load(&m, format, data, size);
	if (err == MESH_OK)
		err = mesh_render(&m, width, height, rgb);
	mesh_release(&m);
	return err;
}
