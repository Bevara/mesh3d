/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / 3D model loader: STL, Wavefront OBJ, PLY,
 *  glTF 2.0, 3MF, FBX, LAS, LAZ, E57, USD and CIF, into the scene graph of the compositor.
 *
 *  It is the second filter of this module. dec_mesh3d.c draws a model as a
 *  picture, for a page that shows an image; this one gives the compositor a
 *  scene of X3D nodes, for a canvas in which the model is turned by hand. The
 *  session takes this one when the compositor is there, and the other one
 *  otherwise: a scene has no other way to go, and the picture has a priority of
 *  1, that is, lower.
 *
 *  The functions of the scene graph are in the full solver only. With the
 *  minimal one, which has no compositor, this filter is never used, and its
 *  imports are never called.
 */

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif
#include <gpac/internal/compositor_dev.h>
#include <gpac/constants.h>
#include <gpac/nodes_x3d.h>
#include <stdlib.h>
#include <string.h>

#include "mesh3d.h"

/* The field of view, in radians, and where the sphere of the model fills it. */
#define FIELD_OF_VIEW 0.7f
#define DISTANCE (SFFloat)(2.92 * MESH_RADIUS)
/* The size the canvas takes. */
#define WIDTH 640
#define HEIGHT 480

typedef struct
{
	GF_FilterPid *ipid, *opid;
	GF_Scene *scene;
	MeshFormat format;
	Bool has_format, done;
	u32 checks;          /* of the size of the canvas, still to be made */
} GF_Mesh3DSceneCtx;

typedef struct
{
	GF_SceneGraph *graph;
	GF_Node *root;
	GF_Node **look;      /* the appearance of each material, once made */
	unsigned int nb_look;
} Builder;

/* The compositor opens a sound output, and opens it again once it knows the format.
 * When SDL closes one, it disconnects its audio node but leaves the callback, which
 * the browser may still call: it then writes silence through a device that has been
 * freed, over what was allocated since - this model. So the node of the player loses
 * its callback when it is disconnected. */
static void guard_audio(void)
{
#ifdef __EMSCRIPTEN__
	EM_ASM({
		var sdl = Module["SDL2"];
		var node = sdl && sdl.audio && sdl.audio.scriptProcessorNode;
		if (node && !Object.prototype.hasOwnProperty.call(node, "disconnect"))
			node.disconnect = function() {
				node.onaudioprocess = null;
				return AudioNode.prototype.disconnect.apply(node, arguments);
			};
	});
#endif
}

static GF_Node *new_node(GF_SceneGraph *graph, u32 tag, GF_Node *parent)
{
	GF_Node *node = gf_node_new(graph, tag);
	if (node)
		gf_node_register(node, parent);
	return node;
}

/* Copies count items of size bytes into the array of a field. */
static int fill(void *field, const void *src, u32 count, u32 size)
{
	GenMFField *mf = (GenMFField *)field;
	void *vals = gf_malloc((size_t)count * size);
	if (!vals)
		return MESH_ERR_MEMORY;
	memcpy(vals, src, (size_t)count * size);
	mf->array = vals;
	mf->count = count;
	return MESH_OK;
}

static int add_texture(Builder *b, X_Appearance *look, const Mesh *m, const MeshShape *shape)
{
	unsigned int w, h;
	unsigned char *px;
	int comps, err = mesh_scene_texture(m, shape->mat, &w, &h, &comps, &px);
	X_PixelTexture *tex;
	if (err != MESH_OK)
		return err;
	tex = (X_PixelTexture *)new_node(b->graph, TAG_X3D_PixelTexture, (GF_Node *)look);
	if (tex)
	{
		look->texture = (GF_Node *)tex;
		tex->repeatS = tex->repeatT = GF_FALSE;
		tex->image.pixels = gf_malloc((size_t)w * h * comps);
	}
	if (!tex || !tex->image.pixels)
	{
		free(px);
		return MESH_ERR_MEMORY;
	}
	memcpy(tex->image.pixels, px, (size_t)w * h * comps);
	free(px);
	tex->image.width = w;
	tex->image.height = h;
	tex->image.numComponents = comps;
	gf_node_init((GF_Node *)tex);
	return MESH_OK;
}

static SFColor gray(float v)
{
	SFColor c;
	c.red = c.green = c.blue = v;
	return c;
}

static GF_Node *add_look(Builder *b, X_Shape *node, const Mesh *m, const MeshShape *shape, int *err)
{
	GF_Node *made = shape->mat < b->nb_look ? b->look[shape->mat] : NULL;
	X_Appearance *look;
	if (made)
	{
		gf_node_register(made, (GF_Node *)node);
		return made;
	}
	look = (X_Appearance *)new_node(b->graph, TAG_X3D_Appearance, (GF_Node *)node);
	if (!look)
		return NULL;
	/* without a material, a shape has the colours it holds, without any light */
	if (!shape->unlit || !(shape->c || shape->textured))
	{
		X_Material *mat = (X_Material *)new_node(b->graph, TAG_X3D_Material, (GF_Node *)look);
		SFColor c;
		if (!mat)
			return NULL;
		look->material = (GF_Node *)mat;
		c.red = shape->color[0];
		c.green = shape->color[1];
		c.blue = shape->color[2];
		mat->ambientIntensity = MESH_AMBIENT;
		mat->diffuseColor = shape->unlit ? gray(0) : c;
		mat->emissiveColor = shape->unlit ? c : gray(0);
		mat->specularColor = gray(shape->unlit ? 0 : 0.1f);
		mat->shininess = 0.2f;
		mat->transparency = 1 - shape->alpha;
		gf_node_init((GF_Node *)mat);
	}
	if (shape->textured && (*err = add_texture(b, look, m, shape)) != MESH_OK)
		return NULL;
	gf_node_init((GF_Node *)look);
	if (shape->mat < b->nb_look)
		b->look[shape->mat] = (GF_Node *)look;
	return (GF_Node *)look;
}

static int add_shape(void *udta, const Mesh *m, const MeshShape *shape)
{
	Builder *b = (Builder *)udta;
	int err = MESH_ERR_MEMORY;
	X_IndexedTriangleSet *set;
	X_Shape *node = (X_Shape *)new_node(b->graph, TAG_X3D_Shape, b->root);
	if (!node)
		return err;
	gf_node_list_add_child(&((X_Group *)b->root)->children, (GF_Node *)node);
	node->appearance = add_look(b, node, m, shape, &err);
	set = (X_IndexedTriangleSet *)new_node(b->graph, TAG_X3D_IndexedTriangleSet, (GF_Node *)node);
	if (!node->appearance || !set)
		return err;
	node->geometry = (GF_Node *)set;
	set->solid = shape->cull;
	set->ccw = GF_TRUE;
	set->normalPerVertex = GF_TRUE;
	set->colorPerVertex = GF_TRUE;
	if (fill(&set->index, shape->index, shape->ni, sizeof(SFInt32)) != MESH_OK)
		return err;
	set->coord = new_node(b->graph, TAG_X3D_Coordinate, (GF_Node *)set);
	if (!set->coord || fill(&((X_Coordinate *)set->coord)->point, shape->p, shape->nv, sizeof(SFVec3f)) != MESH_OK)
		return err;
	gf_node_init(set->coord);
	if (shape->n)
	{
		set->normal = new_node(b->graph, TAG_X3D_Normal, (GF_Node *)set);
		if (!set->normal || fill(&((X_Normal *)set->normal)->vector, shape->n, shape->nv, sizeof(SFVec3f)) != MESH_OK)
			return err;
		gf_node_init(set->normal);
	}
	if (shape->c)
	{
		set->color = new_node(b->graph, TAG_X3D_Color, (GF_Node *)set);
		if (!set->color || fill(&((X_Color *)set->color)->color, shape->c, shape->nv, sizeof(SFColor)) != MESH_OK)
			return err;
		gf_node_init(set->color);
	}
	if (shape->t)
	{
		set->texCoord = new_node(b->graph, TAG_X3D_TextureCoordinate, (GF_Node *)set);
		if (!set->texCoord || fill(&((X_TextureCoordinate *)set->texCoord)->point, shape->t, shape->nv, sizeof(SFVec2f)) != MESH_OK)
			return err;
		gf_node_init(set->texCoord);
	}
	gf_node_init((GF_Node *)set);
	gf_node_init((GF_Node *)node);
	return MESH_OK;
}

/* The white behind, the way to turn the model, the first point of view - the
 * one of the picture that dec_mesh3d.c draws - and the lights. */
static int add_surroundings(Builder *b)
{
	/* the compositor draws a sky of two colours, and leaves black one of a single
	 * colour */
	static const SFColor sky[2] = {{1, 1, 1}, {1, 1, 1}};
	static const SFFloat horizon = 1.5708f;
	GF_ChildNodeItem **children = &((X_Group *)b->root)->children;
	SFString *type;
	u32 i;
	X_Background *back = (X_Background *)new_node(b->graph, TAG_X3D_Background, b->root);
	X_NavigationInfo *nav = (X_NavigationInfo *)new_node(b->graph, TAG_X3D_NavigationInfo, b->root);
	X_Viewpoint *view = (X_Viewpoint *)new_node(b->graph, TAG_X3D_Viewpoint, b->root);
	if (!back || !nav || !view)
		return MESH_ERR_MEMORY;
	gf_node_list_add_child(children, (GF_Node *)back);
	gf_node_list_add_child(children, (GF_Node *)nav);
	gf_node_list_add_child(children, (GF_Node *)view);

	gf_sg_vrml_mf_reset(&back->skyColor, GF_SG_VRML_MFCOLOR);
	gf_sg_vrml_mf_reset(&back->skyAngle, GF_SG_VRML_MFFLOAT);
	if (fill(&back->skyColor, sky, 2, sizeof(SFColor)) != MESH_OK || fill(&back->skyAngle, &horizon, 1, sizeof(SFFloat)) != MESH_OK)
		return MESH_ERR_MEMORY;

	gf_sg_vrml_mf_reset(&nav->type, GF_SG_VRML_MFSTRING);
	if (gf_sg_vrml_mf_append(&nav->type, GF_SG_VRML_MFSTRING, (void **)&type) != GF_OK)
		return MESH_ERR_MEMORY;
	type->buffer = gf_strdup("EXAMINE");
	nav->headlight = GF_FALSE;

	view->fieldOfView = FIELD_OF_VIEW;
	view->position.x = 0.45315389f * DISTANCE;
	view->position.y = 0.42261826f * DISTANCE;
	view->position.z = 0.78488557f * DISTANCE;
	view->orientation.x = -0.62837069f;
	view->orientation.y = 0.75947439f;
	view->orientation.z = 0.16837142f;
	view->orientation.q = 0.67834966f;

	gf_node_init((GF_Node *)back);
	gf_node_init((GF_Node *)nav);
	gf_node_init((GF_Node *)view);
	for (i = 0; i < MESH_LIGHTS; i++)
	{
		X_DirectionalLight *light = (X_DirectionalLight *)new_node(b->graph, TAG_X3D_DirectionalLight, b->root);
		if (!light)
			return MESH_ERR_MEMORY;
		gf_node_list_add_child(children, (GF_Node *)light);
		light->direction.x = -mesh_lights[i].to[0];
		light->direction.y = -mesh_lights[i].to[1];
		light->direction.z = -mesh_lights[i].to[2];
		light->intensity = mesh_lights[i].power;
		light->ambientIntensity = i ? 0 : 1;
		light->on = GF_TRUE;
		gf_node_init((GF_Node *)light);
	}
	return MESH_OK;
}

static int build(GF_Mesh3DSceneCtx *ctx, const u8 *data, u32 size)
{
	Mesh m;
	Builder b;
	int err = mesh_load(&m, ctx->format, data, size);
	memset(&b, 0, sizeof(b));
	b.graph = ctx->scene->graph;
	if (err == MESH_OK)
	{
		b.nb_look = (unsigned int)m.nmat;
		b.look = calloc(m.nmat ? m.nmat : 1, sizeof(*b.look));
		b.root = b.look ? new_node(b.graph, TAG_X3D_Group, NULL) : NULL;
		err = b.root ? add_surroundings(&b) : MESH_ERR_MEMORY;
		/* the graph owns the nodes from now on, whatever happens */
		if (b.root)
			gf_sg_set_root_node(b.graph, b.root);
		gf_sg_set_scene_size_info(b.graph, WIDTH, HEIGHT, GF_TRUE);
	}
	if (err == MESH_OK)
		err = mesh_scene(&m, add_shape, &b);
	if (err == MESH_OK)
		gf_node_init(b.root);
	free(b.look);
	mesh_release(&m);
	return err;
}

static GF_Err mesh3dscene_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_FilterEvent evt;
	GF_Mesh3DSceneCtx *ctx = (GF_Mesh3DSceneCtx *)gf_filter_get_udta(filter);

	if (is_remove)
	{
		if (ctx->opid)
			gf_filter_pid_remove(ctx->opid);
		ctx->opid = ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	guard_audio();
	if (ctx->ipid)
		return ctx->ipid == pid ? GF_OK : GF_REQUIRES_NEW_INSTANCE;

	p = gf_filter_pid_get_property(pid, GF_PROP_PID_FILE_EXT);
	ctx->has_format = p && p->value.string && mesh_format_from_ext(p->value.string, &ctx->format);

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);
	/* the compositor only plays the scene: the file has to be asked for */
	GF_FEVT_INIT(evt, GF_FEVT_PLAY, pid);
	evt.play.start_range = 0;
	evt.play.full_file_only = GF_TRUE;
	gf_filter_pid_send_event(pid, &evt);

	ctx->opid = gf_filter_pid_new(filter);
	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_SCENE));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_IN_IOD, &PROP_BOOL(GF_TRUE));
	return GF_OK;
}

static Bool mesh3dscene_process_event(GF_Filter *filter, const GF_FilterEvent *evt)
{
	GF_Mesh3DSceneCtx *ctx = (GF_Mesh3DSceneCtx *)gf_filter_get_udta(filter);
	GF_ObjectManager *odm;
	switch (evt->base.type)
	{
	case GF_FEVT_PLAY:
		return GF_TRUE;
	case GF_FEVT_ATTACH_SCENE:
		if (!evt->attach_scene.on_pid || evt->attach_scene.on_pid != ctx->opid)
			return GF_FALSE;
		odm = evt->attach_scene.object_manager;
		if (!ctx->scene)
			ctx->scene = odm->subscene ? odm->subscene : odm->parentscene;
		gf_filter_post_process_task(filter);
		return GF_TRUE;
	case GF_FEVT_RESET_SCENE:
		/* the scene is going, and its nodes with it */
		ctx->scene = NULL;
		ctx->done = GF_TRUE;
		return GF_FALSE;
	default:
		return GF_FALSE;
	}
}

static GF_Err mesh3dscene_process(GF_Filter *filter)
{
	GF_Mesh3DSceneCtx *ctx = (GF_Mesh3DSceneCtx *)gf_filter_get_udta(filter);
	GF_FilterPacket *pck;
	const u8 *data;
	const char *why;
	u32 size;
	int res = MESH_ERR_VARIANT;

	guard_audio();
	if (ctx->done)
	{
		/* The compositor opens a window of its default size first, and hears about
		 * it later than about the size of the scene, which is then forgotten. So
		 * the size is asked for again, for a second. */
		if (ctx->scene && ctx->checks)
		{
			GF_Compositor *compositor = ctx->scene->compositor;
			if (compositor->display_width != WIDTH || compositor->display_height != HEIGHT)
				gf_sc_set_size(compositor, WIDTH, HEIGHT);
			if (--ctx->checks)
				gf_filter_ask_rt_reschedule(filter, 50000);
		}
		return GF_OK;
	}
	if (!ctx->ipid)
		return GF_OK;
	if (!ctx->scene)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (!gf_filter_pid_is_eos(ctx->ipid))
			return GF_OK;
		ctx->done = GF_TRUE;
		gf_filter_pid_set_eos(ctx->opid);
		return GF_EOS;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (data && ctx->has_format)
		res = build(ctx, data, size);
	gf_filter_pid_drop_packet(ctx->ipid);
	ctx->done = GF_TRUE;

	if (res == MESH_OK)
	{
		/* no end of stream: the compositor would take the scene for finished, and
		 * run without ever giving the page its turn */
		gf_scene_attach_to_compositor(ctx->scene);
		ctx->checks = 20;
		gf_filter_ask_rt_reschedule(filter, 50000);
		return GF_OK;
	}
	why = res == MESH_ERR_MEMORY ? "Not enough memory" :
	      res == MESH_ERR_VARIANT ? "Unsupported variant of this format" :
	      res == MESH_ERR_EXTERNAL ? "The data of this model are in other files: a .glb or a .usdz holds them all" :
	      res == MESH_ERR_EMPTY ? "Nothing to draw in this file" : "Truncated or malformed file";
	GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[Mesh3DScene] %s\n", why));
	gf_filter_pid_set_eos(ctx->opid);
	return res == MESH_ERR_MEMORY ? GF_OUT_OF_MEM :
	       res == MESH_ERR_VARIANT || res == MESH_ERR_EXTERNAL ? GF_NOT_SUPPORTED : GF_NON_COMPLIANT_BITSTREAM;
}

/* No MIME type here: a filter that has some is only given the files that come with
 * one of them, and web servers have types of their own for these (application/x-tgif
 * for an OBJ). The extension is what tells the format in any case. */
static const GF_FilterCapability Mesh3DSceneCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, MESH3D_EXTENSIONS),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_SCENE),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister Mesh3DSceneRegister = {
	.name = "mesh3dscene",
	GF_FS_SET_DESCRIPTION("3D model scene (STL, OBJ, PLY, glTF, 3MF, FBX, LAS, E57, USDZ, CIF)")
		GF_FS_SET_HELP("This filter gives a 3D model to the compositor as a scene, in which the model can be turned by hand. It reads the formats of mesh3ddec.")
			.private_size = sizeof(GF_Mesh3DSceneCtx),
	.flags = GF_FS_REG_MAIN_THREAD,
	SETCAPS(Mesh3DSceneCaps),
	.configure_pid = mesh3dscene_configure_pid,
	.process = mesh3dscene_process,
	.process_event = mesh3dscene_process_event,
};

const GF_FilterRegister *mesh3dscene_register(GF_FilterSession *session)
{
	return &Mesh3DSceneRegister;
}
