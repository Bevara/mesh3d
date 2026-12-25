/*
 *  One file of a USD scene: binary (crate, .usdc) or text (.usda) - see
 *  usd_layer.c. Both give the same tree of nodes, whose fields are decoded only
 *  when they are asked for.
 */

#ifndef _USD_LAYER_H_
#define _USD_LAYER_H_

#include <stddef.h>

#include "mesh3d.h"

/* Memory given back all at once, back to a mark. err stays set after the first
 * failure, and every allocation then returns NULL. */
typedef struct UsdBlock UsdBlock;
typedef struct
{
	UsdBlock *last;
	size_t total;        /* in use */
	double work;         /* asked for since the beginning, given back or not */
	int err;
} UsdArena;

typedef struct
{
	UsdBlock *block;
	size_t used;
} UsdMark;

void *usd_alloc(UsdArena *a, size_t count, size_t item);  /* zeroed */
UsdMark usd_mark(const UsdArena *a);
void usd_release(UsdArena *a, UsdMark mark);

typedef enum { USD_NONE = 0, USD_BLOCK, USD_NUMBERS, USD_ITEMS } UsdKind;
typedef enum { USD_EXPLICIT = 0, USD_PREPEND, USD_APPEND, USD_DELETE } UsdListOp;

typedef struct
{
	const char *s;       /* text, token, name of a file, or path */
	const char *path;    /* of a reference: the path in that file; the value of a selection */
	UsdListOp op;
} UsdItem;

typedef struct
{
	UsdKind kind;
	int is_array;
	size_t count;        /* items */
	int comps;           /* numbers per item; quaternions have their real part first */
	double *num;
	UsdItem *item;
} UsdValue;

typedef struct
{
	const char *name;
	unsigned long long rep;  /* crate: where the value is */
	UsdValue *value;         /* text: the value */
} UsdField;

typedef enum { USD_PRIM = 0, USD_PROPERTY, USD_VARIANT } UsdNodeKind;

typedef struct UsdNode
{
	const char *name;    /* "{set=selection}" for a variant */
	UsdNodeKind kind;
	int has_spec;
	struct UsdNode *parent, *child, *last, *next;
	UsdField *field;
	size_t nfield;
} UsdNode;

typedef struct UsdLayer
{
	UsdArena *arena;
	const char *name;    /* in the package */
	unsigned char *data; /* the file, of the package's reader */
	size_t size;
	UsdNode *root;
	struct UsdLayer *next;
	/* crate */
	int version;
	const char **token;
	size_t ntoken;
	const unsigned char *string;
	size_t nstring;
	UsdNode **path;
	size_t npath;
} UsdLayer;

/* Reads l->data, which has a zero after it. */
int usd_open_layer(UsdLayer *l);
UsdNode *usd_child(const UsdNode *n, UsdNodeKind kind, const char *name);
/* The value of a field, or one of the kind USD_NONE. Time samples give the first
 * one. */
UsdValue usd_field(UsdLayer *l, const UsdNode *n, const char *name);
int usd_has_field(const UsdNode *n, const char *name);

#endif
