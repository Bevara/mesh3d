/*
 *  A 3D model in memory, as the filters that read models give it to mesh3d,
 *  which draws it.
 *
 *  mesh.h, mesh_core.c and mesh_chunk.c are the same in all of them. None of
 *  these files depends on GPAC or emscripten, so they can be compiled natively
 *  and checked against another implementation.
 */

#ifndef _MESH_H_
#define _MESH_H_

#include <stddef.h>

#define MESH_OK              0
#define MESH_ERR_MEMORY     -1
#define MESH_ERR_BITSTREAM  -2   /* truncated, or not the format claimed */
#define MESH_ERR_VARIANT    -3   /* a variant of the format not handled here */
#define MESH_ERR_EXTERNAL   -4   /* data in other files */
#define MESH_ERR_EMPTY      -5   /* nothing to draw */

/* ---- what the readers fill, and the renderer reads ---- */

typedef struct
{
	float p[3];
	float n[3];          /* 0,0,0 without a normal: the face's is used */
	float t[2];
	unsigned char c[4];  /* sRGB colour and alpha, 255 when there is none */
} MeshVertex;

typedef struct
{
	unsigned int v[3];
	unsigned int mat;
} MeshTri;

typedef enum { MESH_OPAQUE = 0, MESH_MASK, MESH_BLEND } MeshAlpha;
typedef enum { MESH_REPEAT = 0, MESH_CLAMP, MESH_MIRROR } MeshWrap;

typedef struct
{
	float color[4];      /* linear light, multiplies the vertex colour */
	int tex;             /* index in Mesh.tex, or -1 */
	float uv[6];         /* u' = uv0 u + uv1 v + uv2, v' = uv3 u + uv4 v + uv5 */
	MeshWrap wrap[2];
	MeshAlpha alpha;
	float cutoff;
	int cull;            /* the back faces are not drawn */
	int unlit;
} MeshMaterial;

typedef struct
{
	unsigned int w, h;
	unsigned char *px;   /* RGBA, malloc()'d */
} MeshTexture;

typedef struct
{
	MeshVertex *v;
	size_t nv, cv;
	MeshTri *t;          /* without triangles, the vertices are drawn as points */
	size_t nt, ct;
	MeshMaterial *mat;   /* 0 is the default material */
	size_t nmat, cmat;
	MeshTexture *tex;
	size_t ntex, ctex;
	int z_up;            /* the Z axis points up, rather than Y */
	int colored;         /* the vertices or materials have colours of their own */
} Mesh;

int mesh_init(Mesh *m);
void mesh_release(Mesh *m);
void mesh_material_default(MeshMaterial *mat);
/* Make room for n more elements. */
int mesh_grow(void **array, size_t *cap, size_t count, size_t more, size_t item);
int mesh_add_vertices(Mesh *m, size_t n, MeshVertex **out);
int mesh_add_triangle(Mesh *m, size_t a, size_t b, size_t c, unsigned int mat);
/* The triangles from the given one on are the fan of one polygon: when it is
 * concave, they are replaced by others that stay inside it. */
void mesh_cut_polygon(Mesh *m, size_t from);

/* A decimal number at *p, blanks before it skipped. 0 if there is none. */
int mesh_number(const char **p, const char *end, double *v);
unsigned char mesh_linear_to_srgb8(double v);
double mesh_srgb8_to_linear(unsigned char c);

/* ---- from one filter to the next (mesh_chunk.c) ---- */

/* A model goes through as one stream of the kind below. Its first packet is a
 * MeshHeader, and each array follows in a packet of its own, as it is in memory:
 * v, t, mat, one MeshPicture per texture, and the pixels of each texture. An
 * empty array has no packet. */
#define MESH_STREAM_EXT "bvmesh"
#define MESH_STREAM_MIME "model/x-bevara-mesh"
#define MESH_MAGIC "BVMESH1"

typedef struct
{
	char magic[8];
	unsigned int nv, nt, nmat, ntex;
	unsigned int z_up, colored;
} MeshHeader;

typedef struct
{
	unsigned int w, h;
} MeshPicture;

/* The packets of m in this order; data is 0 after the last one. What is not
 * *borrowed belongs to m, whose pointer to it is given in *owner. */
typedef struct
{
	MeshHeader header;
	MeshPicture *pictures;
} MeshPack;
int mesh_pack(const Mesh *m, MeshPack *pack);
int mesh_pack_chunk(Mesh *m, MeshPack *pack, unsigned int i, const void **data, size_t *size, void ***owner);

/* The other way: the packets are given one after the other, and stay where they
 * are until m has been used: its arrays point into them. Returns MESH_OK, or
 * MESH_ERR_BITSTREAM for a packet that does not fit. */
typedef struct
{
	unsigned int step;
	int complete;
} MeshUnpack;
int mesh_unpack(Mesh *m, MeshUnpack *u, const void *data, size_t size);

#endif
