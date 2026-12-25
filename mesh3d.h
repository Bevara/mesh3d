/*
 *  3D models to a picture: STL, Wavefront OBJ, PLY, glTF 2.0 (GLB), 3MF
 *  and FBX.
 *
 *  The readers (mesh_load.c, mesh_gltf.c, mesh_3mf.c, mesh_fbx.c) all fill the same
 *  Mesh, which mesh_render.c draws in software from one fixed point of view. None of
 *  these files depends on GPAC or emscripten, so they can be compiled natively
 *  and checked against another implementation.
 */

#ifndef _MESH3D_H_
#define _MESH3D_H_

#include <stddef.h>

typedef enum
{
	MESH_STL = 0,
	MESH_OBJ,
	MESH_PLY,
	MESH_GLTF,
	MESH_3MF,
	MESH_FBX,
	MESH_LAS
} MeshFormat;

#define MESH_OK              0
#define MESH_ERR_MEMORY     -1
#define MESH_ERR_BITSTREAM  -2   /* truncated, or not the format claimed */
#define MESH_ERR_VARIANT    -3   /* a variant of the format not handled here */
#define MESH_ERR_EXTERNAL   -4   /* glTF whose data is in other files */
#define MESH_ERR_EMPTY      -5   /* nothing to draw */

/* Maps a file extension (without the dot, any case) to a format; 0 if it is
 * not one of ours. */
int mesh_format_from_ext(const char *ext, MeshFormat *format);

/* Reads a model and draws it into rgb, width x height x 3 bytes, top row
 * first. */
int mesh_draw_file(MeshFormat format, const unsigned char *data, size_t size,
                   unsigned int width, unsigned int height, unsigned char *rgb);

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
void mesh_free(Mesh *m);
void mesh_material_default(MeshMaterial *mat);
/* Make room for n more elements. */
int mesh_grow(void **array, size_t *cap, size_t count, size_t more, size_t item);
int mesh_add_vertices(Mesh *m, size_t n, MeshVertex **out);
int mesh_add_triangle(Mesh *m, size_t a, size_t b, size_t c, unsigned int mat);
/* The triangles from the given one on are the fan of one polygon: when it is
 * concave, they are replaced by others that stay inside it. */
void mesh_cut_polygon(Mesh *m, size_t from);

/* Decodes a JPEG or PNG picture into a new texture; *index is -1, without an
 * error, when the picture is of another kind or damaged. */
int mesh_add_picture(Mesh *m, const unsigned char *data, size_t size, int *index);
/* Raw deflate; returns the number of bytes written, or -1. */
long mesh_inflate(unsigned char *out, size_t out_size, const unsigned char *in, size_t in_size);

int mesh_load_stl(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_obj(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_ply(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_gltf(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_3mf(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_fbx(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_las(Mesh *m, const unsigned char *data, size_t size);

int mesh_render(const Mesh *m, unsigned int width, unsigned int height, unsigned char *rgb);

/* A decimal number at *p, blanks before it skipped. 0 if there is none. */
int mesh_number(const char **p, const char *end, double *v);
unsigned char mesh_linear_to_srgb8(double v);
double mesh_srgb8_to_linear(unsigned char c);

#endif
