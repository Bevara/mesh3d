/*
 *  The model as the filter that draws it receives it: a file of its own formats
 *  in one packet, or the packets of another filter, which are kept while the
 *  model points into them. Shared by dec_mesh3d.c and scene_mesh3d.c.
 */

#ifndef _MESH_INPUT_H_
#define _MESH_INPUT_H_

#include <gpac/filters.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

typedef struct
{
	Mesh mesh;
	MeshUnpack unpack;
	GF_FilterPacket **kept;
	u32 nb_kept, alloc_kept;
} MeshInput;

#define MESH_WAITING 1   /* for more packets */
#define MESH_NOTHING 2   /* the stream has ended without a model */

static void mesh_input_release(MeshInput *in)
{
	u32 i;
	if (in->kept || in->unpack.step)
	{
		/* only the list of the textures is ours */
		free(in->mesh.tex);
		for (i = 0; i < in->nb_kept; i++)
			gf_filter_pck_unref(in->kept[i]);
		free(in->kept);
	}
	else
		mesh_release(&in->mesh);
	memset(in, 0, sizeof(*in));
}

/* MESH_OK once in->mesh is whole. */
static int mesh_input_read(MeshInput *in, GF_FilterPid *pid, MeshFormat format)
{
	GF_FilterPacket *pck;
	while ((pck = gf_filter_pid_get_packet(pid)))
	{
		const u8 *data;
		u32 size;
		int err = MESH_ERR_BITSTREAM;
		data = gf_filter_pck_get_data(pck, &size);
		if (!data)
			;
		else if (format != MESH_STREAM)
			err = mesh_load(&in->mesh, format, data, size);
		else
		{
			err = mesh_unpack(&in->mesh, &in->unpack, data, size);
			if (err == MESH_OK && in->nb_kept == in->alloc_kept)
			{
				u32 n = in->alloc_kept ? in->alloc_kept * 2 : 16;
				GF_FilterPacket **kept = realloc(in->kept, n * sizeof(*kept));
				if (kept)
				{
					in->kept = kept;
					in->alloc_kept = n;
				}
				else
					err = MESH_ERR_MEMORY;
			}
			if (err == MESH_OK && gf_filter_pck_ref(&pck) != GF_OK)
				err = MESH_ERR_MEMORY;
			if (err == MESH_OK)
			{
				in->kept[in->nb_kept++] = pck;
				if (!in->unpack.complete)
					err = MESH_WAITING;
			}
		}
		gf_filter_pid_drop_packet(pid);
		if (err != MESH_WAITING)
			return err;
	}
	return !gf_filter_pid_is_eos(pid) ? MESH_WAITING : in->unpack.step ? MESH_ERR_BITSTREAM : MESH_NOTHING;
}

static const char *mesh_input_error(int err)
{
	return err == MESH_ERR_MEMORY ? "Not enough memory" :
	       err == MESH_ERR_VARIANT ? "Unsupported variant of this format" :
	       err == MESH_ERR_EMPTY ? "Nothing to draw in this file" : "Truncated or malformed file";
}

#endif
