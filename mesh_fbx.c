/*
 *  FBX, binary or text, versions 3000 to 7700 - see mesh3d.h. The parsing and
 *  the skinning are ufbx's; the scene is flattened into one Mesh, as it is
 *  without any animation.
 */

#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

/* only what is used here: neither subdivision, NURBS, geometry caches,
 * animation nor files */
#define UFBX_MINIMAL
#define UFBX_ENABLE_SCENE_EVALUATION
#define UFBX_ENABLE_SKINNING_EVALUATION
#define UFBX_ENABLE_TRIANGULATION
#define UFBX_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "ufbx/ufbx.c"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#ifdef __EMSCRIPTEN__
/* the page's main module does not export these two */
double fmin(double a, double b) { return a != a ? b : b != b ? a : a < b ? a : b; }
double fmax(double a, double b) { return a != a ? b : b != b ? a : a > b ? a : b; }
#endif

/* a file that asks for more is refused rather than the page brought down */
#define MAX_MEMORY ((size_t)1 << 30)

static float unit(double v) { return !(v > 0) ? 0 : v >= 1 ? 1 : (float)v; }

/* The picture of a material's texture: the file itself, below the layers and
 * the shaders it may go through. */
static const ufbx_texture *file_of(const ufbx_texture *t)
{
	if (t && t->type != UFBX_TEXTURE_FILE)
		t = t->file_textures.count ? t->file_textures.data[0] : NULL;
	return t;
}

/* textures[i]: -2 not decoded yet, -1 not usable, or the one in m */
static int add_material(Mesh *m, const ufbx_material *u, int *textures, unsigned int *index)
{
	const ufbx_material_map *color = &u->fbx.diffuse_color, *factor = &u->fbx.diffuse_factor;
	const ufbx_texture *t;
	MeshMaterial mat;
	double f, opacity = 1;
	int err, k;

	mesh_material_default(&mat);
	if (!color->has_value && !color->texture)
	{
		color = &u->pbr.base_color;
		factor = &u->pbr.base_factor;
	}
	f = factor->has_value ? factor->value_real : 1;
	/* the colours are those of the modeller's screen */
	if (color->has_value)
		for (k = 0; k < 3; k++)
			mat.color[k] = (float)mesh_srgb8_to_linear((unsigned char)(unit(color->value_vec4.v[k] * f) * 255 + 0.5f));
	if (u->pbr.opacity.has_value)
		opacity = u->pbr.opacity.value_real;
	/* (one that is quite transparent is most often a misread of the factor) */
	if (opacity > 0 && opacity < 0.999)
	{
		mat.color[3] = (float)opacity;
		mat.alpha = MESH_BLEND;
	}
	t = color->texture_enabled || !color->has_value ? file_of(color->texture) : NULL;
	if (t)
	{
		int *known = &textures[t->typed_id];
		if (*known == -2)
		{
			const ufbx_blob *b = t->content.size ? &t->content : t->video ? &t->video->content : NULL;
			*known = -1;
			if (b && b->size)
			{
				err = mesh_add_picture(m, b->data, b->size, known);
				if (err != MESH_OK)
					return err;
			}
		}
		mat.tex = *known;
		if (mat.tex >= 0)
		{
			/* the colour is what the texture replaces */
			mat.color[0] = mat.color[1] = mat.color[2] = 1;
			mat.wrap[0] = t->wrap_u == UFBX_WRAP_CLAMP ? MESH_CLAMP : MESH_REPEAT;
			mat.wrap[1] = t->wrap_v == UFBX_WRAP_CLAMP ? MESH_CLAMP : MESH_REPEAT;
			if (t->has_uv_transform)
			{
				const ufbx_matrix *q = &t->uv_to_texture;
				mat.uv[0] = (float)q->m00;
				mat.uv[1] = (float)q->m01;
				mat.uv[2] = (float)q->m03;
				mat.uv[3] = (float)q->m10;
				mat.uv[4] = (float)q->m11;
				mat.uv[5] = (float)q->m13;
			}
			/* the pictures of FBX start at the bottom */
			for (k = 3; k < 6; k++)
				mat.uv[k] = -mat.uv[k];
			mat.uv[5] += 1;
		}
	}
	mat.cull = 0;
	err = mesh_grow((void **)&m->mat, &m->cmat, m->nmat, 1, sizeof(MeshMaterial));
	if (err != MESH_OK)
		return err;
	m->mat[m->nmat] = mat;
	*index = (unsigned int)m->nmat++;
	return MESH_OK;
}

/* Hidden, or a simplified copy of what a level of detail already shows. */
static int hidden(const ufbx_node *node, int all)
{
	if (!node->visible && !all)
		return 1;
	for (; node && node->parent; node = node->parent)
		if (node->parent->attrib_type == UFBX_ELEMENT_LOD_GROUP && node->parent->children.data[0] != node)
			return 1;
	return 0;
}

static int add_mesh(Mesh *m, const ufbx_node *node, const unsigned int *materials)
{
	const ufbx_mesh *mesh = node->mesh;
	const ufbx_matrix *world = mesh->skinned_is_local ? &node->geometry_to_world : &ufbx_identity_matrix;
	const ufbx_matrix normal = ufbx_matrix_for_normals(world);
	const int normals = mesh->skinned_normal.exists, uvs = mesh->vertex_uv.exists, colors = mesh->vertex_color.exists;
	const int flip = ufbx_matrix_determinant(world) < 0;
	uint32_t *tri;
	MeshVertex *v;
	size_t base = m->nv, i;
	int err, k;

	if (!mesh->num_indices || !mesh->max_face_triangles)
		return MESH_OK;
	err = mesh_add_vertices(m, mesh->num_indices, &v);
	if (err != MESH_OK)
		return err;
	for (i = 0; i < mesh->num_indices; i++)
	{
		const ufbx_vec3 p = ufbx_transform_position(world, ufbx_get_vertex_vec3(&mesh->skinned_position, i));
		for (k = 0; k < 3; k++)
			v[i].p[k] = (float)p.v[k];
		if (normals)
		{
			ufbx_vec3 n = ufbx_get_vertex_vec3(&mesh->skinned_normal, i);
			n = ufbx_vec3_normalize(ufbx_transform_direction(&normal, n));
			for (k = 0; k < 3; k++)
				v[i].n[k] = (float)n.v[k];
		}
		if (uvs)
		{
			const ufbx_vec2 t = ufbx_get_vertex_vec2(&mesh->vertex_uv, i);
			v[i].t[0] = (float)t.x;
			v[i].t[1] = (float)t.y;
		}
		if (colors)
		{
			const ufbx_vec4 c = ufbx_get_vertex_vec4(&mesh->vertex_color, i);
			for (k = 0; k < 3; k++)
				v[i].c[k] = (unsigned char)(unit(c.v[k]) * 255 + 0.5f);
		}
	}
	if (colors)
		m->colored = 1;

	if (mesh->max_face_triangles > MAX_MEMORY / 12)
		return MESH_ERR_MEMORY;
	tri = malloc(mesh->max_face_triangles * 3 * sizeof(*tri));
	if (!tri)
		return MESH_ERR_MEMORY;
	for (i = 0; i < mesh->num_faces && err == MESH_OK; i++)
	{
		const uint32_t slot = i < mesh->face_material.count ? mesh->face_material.data[i] : 0;
		const ufbx_material *u = slot < node->materials.count ? node->materials.data[slot] :
		                         slot < mesh->materials.count ? mesh->materials.data[slot] : NULL;
		const unsigned int mat = u ? materials[u->typed_id] : 0;
		uint32_t n, j;
		if (i < mesh->face_hole.count && mesh->face_hole.data[i])
			continue;
		n = ufbx_triangulate_face(tri, mesh->max_face_triangles * 3, mesh, mesh->faces.data[i]);
		for (j = 0; j < n && err == MESH_OK; j++)
			err = mesh_add_triangle(m, base + tri[j * 3], base + tri[j * 3 + (flip ? 2 : 1)], base + tri[j * 3 + (flip ? 1 : 2)], mat);
	}
	free(tri);
	return err;
}

int mesh_load_fbx(Mesh *m, const unsigned char *data, size_t size)
{
	ufbx_load_opts opts;
	ufbx_error error;
	ufbx_scene *scene;
	unsigned int *materials = NULL;
	int *textures = NULL, err = MESH_OK;
	size_t i;
	int all = 1;

	memset(&opts, 0, sizeof(opts));
	opts.file_format = UFBX_FILE_FORMAT_FBX;
	opts.ignore_animation = true;
	opts.evaluate_skinning = true;
	opts.target_axes = ufbx_axes_right_handed_y_up;
	opts.index_error_handling = UFBX_INDEX_ERROR_HANDLING_CLAMP;
	opts.node_depth_limit = 256;
	opts.temp_allocator.memory_limit = opts.result_allocator.memory_limit = MAX_MEMORY;
	scene = ufbx_load_memory(data, size, &opts, &error);
	if (!scene)
		return error.type == UFBX_ERROR_OUT_OF_MEMORY || error.type == UFBX_ERROR_MEMORY_LIMIT ? MESH_ERR_MEMORY :
		       error.type == UFBX_ERROR_UNSUPPORTED_VERSION ? MESH_ERR_VARIANT : MESH_ERR_BITSTREAM;

	materials = calloc(scene->materials.count + 1, sizeof(*materials));
	textures = malloc((scene->textures.count + 1) * sizeof(*textures));
	if (!materials || !textures)
		err = MESH_ERR_MEMORY;
	for (i = 0; i < scene->textures.count && err == MESH_OK; i++)
		textures[i] = -2;
	for (i = 0; i < scene->materials.count && err == MESH_OK; i++)
		err = add_material(m, scene->materials.data[i], textures, &materials[i]);
	if (scene->materials.count)
		m->colored = 1;
	/* (the files of 3ds Max 6 and 7 say that everything is hidden) */
	for (i = 0; i < scene->nodes.count; i++)
		if (scene->nodes.data[i]->mesh && scene->nodes.data[i]->visible)
			all = 0;
	for (i = 0; i < scene->nodes.count && err == MESH_OK; i++)
		if (scene->nodes.data[i]->mesh && !hidden(scene->nodes.data[i], all))
			err = add_mesh(m, scene->nodes.data[i], materials);

	free(materials);
	free(textures);
	ufbx_free_scene(scene);
	return err;
}
