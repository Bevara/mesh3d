/*
 *  3D models to a picture. STL, Wavefront OBJ and PLY are read here
 *  (mesh_load.c); the other formats by filters of their own, which pass on what
 *  they have read as it is in memory (mesh.h). mesh_render.c draws it in software
 *  from one fixed point of view, mesh_scene.c cuts it into shapes for a scene.
 *  None of these files depends on GPAC or emscripten.
 */

#ifndef _MESH3D_H_
#define _MESH3D_H_

#include "mesh.h"

typedef enum
{
	MESH_STREAM = 0,     /* read by another filter */
	MESH_STL,
	MESH_OBJ,
	MESH_PLY
} MeshFormat;

/* What the two filters of this module take. */
#define MESH3D_EXTENSIONS "stl|obj|ply|bvmesh"
#define MESH3D_MIME_TYPES "model/stl|application/sla|application/vnd.ms-pki.stl|model/obj|model/ply|model/x-bevara-mesh"

/* Maps a file extension (without the dot, any case) to a format; 0 if it is
 * not one of ours. */
int mesh_format_from_ext(const char *ext, MeshFormat *format);

int mesh_load_stl(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_obj(Mesh *m, const unsigned char *data, size_t size);
int mesh_load_ply(Mesh *m, const unsigned char *data, size_t size);
/* Any of the three. m is to be freed whatever the result. */
int mesh_load(Mesh *m, MeshFormat format, const unsigned char *data, size_t size);

/* Draws into rgb, width x height x 3 bytes, top row first. */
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

#endif
