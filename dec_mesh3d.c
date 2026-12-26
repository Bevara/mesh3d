/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / 3D model filter: STL, Wavefront OBJ, PLY,
 *  glTF 2.0, 3MF, FBX, LAS, LAZ, E57, USD and CIF, drawn as one picture.
 *
 *  The readers and the software renderer (mesh_*.c) have no GPAC dependency,
 *  see mesh3d.h. The format is chosen from the file extension: a text STL, an
 *  OBJ and a ZIP package have no magic number of their own.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>
#include <stdlib.h>

#include "mesh3d.h"

typedef struct
{
	GF_FilterPid *ipid, *opid;
	Bool is_playing;
	MeshFormat format;
	Bool has_format;
} GF_Mesh3DDecCtx;

/* The picture has no size of its own: this one. */
#define PIC_WIDTH 1024
#define PIC_HEIGHT 768

static GF_Err mesh3ddec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_Mesh3DDecCtx *ctx = (GF_Mesh3DDecCtx *)gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	/* Resolve the format here rather than in process: the extension is what
	 * selects the decoder, and knowing it early keeps the failure - an
	 * extension we do not serve - out of the data path. */
	ctx->has_format = GF_FALSE;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_FILE_EXT);
	if (p && p->value.string && mesh_format_from_ext(p->value.string, &ctx->format))
		ctx->has_format = GF_TRUE;

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_VISUAL));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_RGB));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(PIC_WIDTH));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(PIC_HEIGHT));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(PIC_WIDTH * 3));

	return GF_OK;
}

static Bool mesh3ddec_process_event(GF_Filter *filter, const GF_FilterEvent *evt)
{
	GF_Mesh3DDecCtx *ctx = (GF_Mesh3DDecCtx *)gf_filter_get_udta(filter);
	switch (evt->base.type)
	{
	case GF_FEVT_PLAY:
		ctx->is_playing = GF_TRUE;
		return GF_FALSE;
	case GF_FEVT_STOP:
		ctx->is_playing = GF_FALSE;
		return GF_FALSE;
	default:
		return GF_FALSE;
	}
}

static GF_Err mesh3ddec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck, *dst_pck;
	u8 *data, *output;
	u32 size;
	int res;
	GF_Mesh3DDecCtx *ctx = (GF_Mesh3DDecCtx *)gf_filter_get_udta(filter);

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = (u8 *)gf_filter_pck_get_data(pck, &size);
	if (!data)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_IO_ERR;
	}
	if (!ctx->has_format)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[Mesh3DDec] No file extension to select a decoder from\n"));
		return GF_NOT_SUPPORTED;
	}

	dst_pck = gf_filter_pck_new_alloc(ctx->opid, PIC_WIDTH * PIC_HEIGHT * 3, &output);
	if (!dst_pck)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OUT_OF_MEM;
	}
	res = mesh_draw_file(ctx->format, data, size, PIC_WIDTH, PIC_HEIGHT, output);
	gf_filter_pid_drop_packet(ctx->ipid);
	if (res != MESH_OK)
		gf_filter_pck_discard(dst_pck);

	switch (res)
	{
	case MESH_OK:
		break;
	case MESH_ERR_MEMORY:
		return GF_OUT_OF_MEM;
	case MESH_ERR_VARIANT:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[Mesh3DDec] Unsupported variant of this format\n"));
		return GF_NOT_SUPPORTED;
	case MESH_ERR_EXTERNAL:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[Mesh3DDec] The data of this model are in other files: a .glb or a .usdz holds them all\n"));
		return GF_NOT_SUPPORTED;
	case MESH_ERR_EMPTY:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[Mesh3DDec] Nothing to draw in this file\n"));
		return GF_NON_COMPLIANT_BITSTREAM;
	default:
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[Mesh3DDec] Truncated or malformed file\n"));
		return GF_NON_COMPLIANT_BITSTREAM;
	}

	gf_filter_pck_set_cts(dst_pck, 0);
	gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
	gf_filter_pck_send(dst_pck);

	gf_filter_pid_set_eos(ctx->opid);
	return GF_EOS;
}

static void mesh3ddec_finalize(GF_Filter *filter)
{
}

static const GF_FilterCapability Mesh3DDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, MESH3D_EXTENSIONS),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, MESH3D_MIME_TYPES),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister Mesh3DDecoderRegister = {
	.name = "mesh3ddec",
	GF_FS_SET_DESCRIPTION("3D model viewer (STL, OBJ, PLY, glTF, 3MF, FBX, USDZ, CIF)")
		GF_FS_SET_HELP("This filter draws 3D models as a picture of 1024 x 768 pixels: STL, Wavefront OBJ, PLY, glTF 2.0 (GLB, or glTF with its data inside), 3MF, FBX, LAS, LAZ, E57, USD (USDZ) and CIF (crystals and proteins). The point of view is fixed: from the front, to the right and above. Animations are not played, and the materials an OBJ keeps in another file are not seen.")
			.private_size = sizeof(GF_Mesh3DDecCtx),
	/* after mesh3dscene, when the session can take either: see scene_mesh3d.c */
	.priority = 1,
	SETCAPS(Mesh3DDecCaps),
	.configure_pid = mesh3ddec_configure_pid,
	.process = mesh3ddec_process,
	.process_event = mesh3ddec_process_event,
	.finalize = mesh3ddec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE mesh3ddec_register(GF_FilterSession *session)
{
	return &Mesh3DDecoderRegister;
}

const GF_FilterRegister *mesh3dscene_register(GF_FilterSession *session);

#include "filter_register.h"
__attribute__((constructor))
void register_mesh3ddec(void) {
    /* the scene first: behind a filter that gives a model (gpcc), the session looks
     * for the whole chain at once and does not compare the priorities, so that the
     * first of the two that reaches the compositor is taken */
    gf_filter_auto_register("mesh3dscene", mesh3dscene_register);
    gf_filter_auto_register("mesh3ddec", mesh3ddec_register);
}
