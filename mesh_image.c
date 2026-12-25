/*
 *  Pictures of the textures, and the deflate of 3MF packages: stb_image.
 */

#include <limits.h>
#include <stdlib.h>

#include "mesh3d.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_FAILURE_STRINGS
#define STBI_MAX_DIMENSIONS 16384
#define STBI_ASSERT(x) ((void)0)
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#include "stb/stb_image.h"

int mesh_add_picture(Mesh *m, const unsigned char *data, size_t size, int *index)
{
	int w, h, n, err;
	unsigned char *px;
	*index = -1;
	if (size > INT_MAX || !stbi_info_from_memory(data, (int)size, &w, &h, &n))
		return MESH_OK;
	/* 64 million pixels: far above any texture, far below the memory of a page */
	if (w <= 0 || h <= 0 || (double)w * h > 64e6)
		return MESH_OK;
	px = stbi_load_from_memory(data, (int)size, &w, &h, &n, 4);
	if (!px)
		return MESH_OK;
	err = mesh_grow((void **)&m->tex, &m->ctex, m->ntex, 1, sizeof(MeshTexture));
	if (err != MESH_OK)
	{
		free(px);
		return err;
	}
	m->tex[m->ntex].w = (unsigned int)w;
	m->tex[m->ntex].h = (unsigned int)h;
	m->tex[m->ntex].px = px;
	*index = (int)m->ntex++;
	return MESH_OK;
}

long mesh_inflate(unsigned char *out, size_t out_size, const unsigned char *in, size_t in_size)
{
	if (out_size > INT_MAX || in_size > INT_MAX)
		return -1;
	return stbi_zlib_decode_noheader_buffer((char *)out, (int)out_size, (const char *)in, (int)in_size);
}
