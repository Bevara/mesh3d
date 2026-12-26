/*
 *  3D models to a picture: STL, Wavefront OBJ, PLY, glTF 2.0 (GLB), 3MF,
 *  FBX, USD (USDZ), CIF (crystals and macromolecules), LAS, LAZ and E57.
 *
 *  The readers (mesh_load.c, mesh_gltf.c, mesh_3mf.c, mesh_fbx.c,
 *  mesh_las.c, mesh_e57.c, mesh_usd.c, mesh_cif.c) all fill the same Mesh, which
 *  mesh_render.c draws in software from one fixed point of view. None of these
 *  files depends on GPAC or emscripten, so they can be compiled natively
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
	MESH_LAS,
	MESH_USD,
	MESH_CIF,
	MESH_E57
} MeshFormat;

/* What the two filters of this module take. */
#define MESH3D_EXTENSIONS "stl|obj|ply|glb|gltf|3mf|fbx|las|laz|e57|usdz|usdc|usda|usd|cif|mmcif"
#define MESH3D_MIME_TYPES "model/stl|application/sla|application/vnd.ms-pki.stl|model/obj|model/ply|model/gltf-binary|model/gltf+json|model/3mf|model/fbx|model/x-fbx|model/vnd.usdz+zip|model/vnd.usda|model/vnd.pixar.usd|application/vnd.autodesk.fbx|chemical/x-cif|chemical/x-mmcif|application/vnd.las|application/vnd.laszip|model/e57|application/vnd.ms-package.3dmanufacturing-3dmodel+xml"

#define MESH_OK              0
#define MESH_ERR_MEMORY     -1
#define MESH_ERR_BITSTREAM  -2   /* truncated, or not the format claimed */
#define MESH_ERR_VARIANT    -3   /* a variant of the format not handled here */
#define MESH_ERR_EXTERNAL   -4   /* data in other files */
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
void mesh_release(Mesh *m);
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
int mesh_load_usd(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_cif(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_las(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_e57(Mesh *m, const unsigned char *data, size_t size);
/* For a cloud without colours: from blue, the lowest, to red. */
int mesh_color_by_height(Mesh *m);

/* Any of them. m is to be freed whatever the result. */
int mesh_load(Mesh *m, MeshFormat format, const unsigned char *data, size_t size);
int mesh_render(const Mesh *m, unsigned int width, unsigned int height, unsigned char *rgb);

/* ---- the same, for a scene (mesh_scene.c) ---- */

/* Of the sphere that the model fills. A step of the mouse wheel moves the eye by
 * half of the width of the canvas, in units of the scene, and five times that
 * when it starts further than 100 units away: this makes it an eighth of the way
 * to the model. */
#define MESH_RADIUS 900.0

typedef struct
{
	unsigned int nv, ni;     /* vertices, and indices: 3 per triangle */
	const float *p, *n, *c;  /* 3 per vertex; n and c may be NULL; colours in sRGB, 0 to 1 */
	const float *t;          /* 2 per vertex, the bottom of the picture at 0; may be NULL */
	const int *index;
	unsigned int mat;        /* two shapes of the same material have the same look */
	int textured;            /* see mesh_scene_texture() */
	int unlit, cull;
	float color[3], alpha;   /* the colour is replaced by c, or by the texture */
} MeshShape;

/* The lights stand still, and it is the eye that turns around the model. When a
 * shape has colours at its vertices, they already have this light in them. */
typedef struct
{
	float to[3], power;      /* to is the direction of the light, seen from the model */
} MeshLight;
#define MESH_LIGHTS 3
#define MESH_AMBIENT 0.34f
extern const MeshLight mesh_lights[MESH_LIGHTS];

/* Called for each shape; what it points to is reused for the next one. Returns
 * MESH_OK to go on. */
typedef int (*mesh_shape_cb)(void *udta, const Mesh *m, const MeshShape *shape);
int mesh_scene(const Mesh *m, mesh_shape_cb cb, void *udta);
/* The picture of a material, malloc()'d, 3 or 4 bytes per pixel, bottom row
 * first, with powers of two for sizes. */
int mesh_scene_texture(const Mesh *m, unsigned int mat, unsigned int *width, unsigned int *height,
                       int *components, unsigned char **pixels);

/* A decimal number at *p, blanks before it skipped. 0 if there is none. */
int mesh_number(const char **p, const char *end, double *v);
unsigned char mesh_linear_to_srgb8(double v);
double mesh_srgb8_to_linear(unsigned char c);

#endif
