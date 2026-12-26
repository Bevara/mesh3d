/*
 *  A model, from the filter that reads it to the one that draws it - see mesh.h.
 *  The same file is in each of the filters that read 3D models.
 */

#include <stdlib.h>
#include <string.h>

#include "mesh.h"

int mesh_pack(const Mesh *m, MeshPack *pack)
{
	size_t i;
	memset(pack, 0, sizeof(*pack));
	if (m->nv > 0x7FFFFFFF / sizeof(MeshVertex) || m->nt > 0x7FFFFFFF / sizeof(MeshTri) || m->nmat > 0x7FFFFFFF / sizeof(MeshMaterial) || m->ntex > 0xFFFF)
		return MESH_ERR_MEMORY;
	memcpy(pack->header.magic, MESH_MAGIC, sizeof(MESH_MAGIC));
	pack->header.nv = (unsigned int)m->nv;
	pack->header.nt = (unsigned int)m->nt;
	pack->header.nmat = (unsigned int)m->nmat;
	pack->header.ntex = (unsigned int)m->ntex;
	pack->header.z_up = m->z_up != 0;
	pack->header.colored = m->colored != 0;
	if (!m->ntex)
		return MESH_OK;
	pack->pictures = malloc(m->ntex * sizeof(MeshPicture));
	if (!pack->pictures)
		return MESH_ERR_MEMORY;
	for (i = 0; i < m->ntex; i++)
	{
		pack->pictures[i].w = m->tex[i].w;
		pack->pictures[i].h = m->tex[i].h;
	}
	return MESH_OK;
}

int mesh_pack_chunk(Mesh *m, MeshPack *pack, unsigned int i, const void **data, size_t *size, void ***owner)
{
	const MeshHeader *h = &pack->header;
	*owner = NULL;
	*data = NULL;
	*size = 0;
	switch (i)
	{
	case 0:
		*data = h;
		*size = sizeof(*h);
		break;
	case 1:
		*owner = (void **)&m->v;
		*size = h->nv * sizeof(MeshVertex);
		break;
	case 2:
		*owner = (void **)&m->t;
		*size = h->nt * sizeof(MeshTri);
		break;
	case 3:
		*owner = (void **)&m->mat;
		*size = h->nmat * sizeof(MeshMaterial);
		break;
	case 4:
		*owner = (void **)&pack->pictures;
		*size = h->ntex * sizeof(MeshPicture);
		break;
	default:
		if (i - 5 >= h->ntex)
			return 0;
		*owner = (void **)&m->tex[i - 5].px;
		*size = (size_t)m->tex[i - 5].w * m->tex[i - 5].h * 4;
	}
	if (*owner)
		*data = **owner;
	return 1;
}

/* Nothing in a packet may lead the drawing out of the arrays. */
static int sound(const Mesh *m)
{
	size_t i;
	int k;
	for (i = 0; i < m->nt; i++)
	{
		for (k = 0; k < 3; k++)
			if (m->t[i].v[k] >= m->nv)
				return 0;
		if (m->t[i].mat >= m->nmat)
			return 0;
	}
	for (i = 0; i < m->nmat; i++)
	{
		const MeshMaterial *a = &m->mat[i];
		if (a->tex < -1 || (a->tex >= 0 && (size_t)a->tex >= m->ntex) || (unsigned int)a->alpha > MESH_BLEND || (unsigned int)a->wrap[0] > MESH_MIRROR || (unsigned int)a->wrap[1] > MESH_MIRROR)
			return 0;
	}
	return 1;
}

/* Whether the packet awaited is empty, and so was not sent. */
static int skipped(const Mesh *m, unsigned int step)
{
	return (step == 1 && !m->nv) || (step == 2 && !m->nt) || (step == 4 && !m->ntex);
}

int mesh_unpack(Mesh *m, MeshUnpack *u, const void *data, size_t size)
{
	size_t i;
	if (u->complete)
		return MESH_ERR_BITSTREAM;
	if (u->step == 0)
	{
		const MeshHeader *h = data;
		memset(m, 0, sizeof(*m));
		if (size != sizeof(*h) || memcmp(h->magic, MESH_MAGIC, sizeof(MESH_MAGIC)) != 0 || !h->nmat || h->nv > 0x7FFFFFFF / sizeof(MeshVertex) || h->nt > 0x7FFFFFFF / sizeof(MeshTri) || h->nmat > 0x7FFFFFFF / sizeof(MeshMaterial) || h->ntex > 0xFFFF)
			return MESH_ERR_BITSTREAM;
		m->nv = h->nv;
		m->nt = h->nt;
		m->nmat = h->nmat;
		m->ntex = h->ntex;
		m->z_up = h->z_up != 0;
		m->colored = h->colored != 0;
		if (m->ntex)
		{
			m->tex = calloc(m->ntex, sizeof(MeshTexture));
			if (!m->tex)
				return MESH_ERR_MEMORY;
		}
	}
	else if (u->step == 1)
	{
		if (size != m->nv * sizeof(MeshVertex))
			return MESH_ERR_BITSTREAM;
		m->v = (MeshVertex *)data;
	}
	else if (u->step == 2)
	{
		if (size != m->nt * sizeof(MeshTri))
			return MESH_ERR_BITSTREAM;
		m->t = (MeshTri *)data;
	}
	else if (u->step == 3)
	{
		if (size != m->nmat * sizeof(MeshMaterial))
			return MESH_ERR_BITSTREAM;
		m->mat = (MeshMaterial *)data;
		if (!sound(m))
			return MESH_ERR_BITSTREAM;
	}
	else if (u->step == 4)
	{
		const MeshPicture *p = data;
		if (size != m->ntex * sizeof(MeshPicture))
			return MESH_ERR_BITSTREAM;
		for (i = 0; i < m->ntex; i++)
		{
			if (!p[i].w || !p[i].h || p[i].w > 65535 || p[i].h > 65535 || p[i].w > 0x7FFFFFFF / 4 / p[i].h)
				return MESH_ERR_BITSTREAM;
			m->tex[i].w = p[i].w;
			m->tex[i].h = p[i].h;
		}
	}
	else
	{
		MeshTexture *t = &m->tex[u->step - 5];
		if (size != (size_t)t->w * t->h * 4)
			return MESH_ERR_BITSTREAM;
		t->px = (unsigned char *)data;
	}
	for (u->step++; skipped(m, u->step); u->step++)
		;
	u->complete = u->step >= 5 && u->step - 5 == m->ntex;
	return MESH_OK;
}
