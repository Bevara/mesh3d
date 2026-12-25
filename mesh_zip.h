/*
 *  The ZIP packages of 3MF and USDZ - see mesh_zip.c.
 */

#ifndef _MESH_ZIP_H_
#define _MESH_ZIP_H_

#include <stddef.h>

typedef struct
{
	const char *name;    /* not terminated */
	size_t len;
	double csize, usize, offset;
	unsigned int method, flags;
} ZipEntry;

typedef struct
{
	const unsigned char *data;
	size_t size;
	ZipEntry *e;
	size_t n, cap;
} Zip;

/* z->e is to be freed whatever the result. */
int mesh_zip_open(Zip *z, const unsigned char *data, size_t size);
const ZipEntry *mesh_zip_find(const Zip *z, const char *name, size_t len);
/* A copy, malloc()'d, with a zero after it. */
int mesh_zip_read(const Zip *z, const ZipEntry *e, unsigned char **out, size_t *size);

#endif
