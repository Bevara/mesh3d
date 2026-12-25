/*
 *  CIF: crystal structures (.cif of crystallography journals and databases) and
 *  macromolecules (mmCIF, of the Protein Data Bank) - see mesh3d.h.
 *
 *  A crystal is drawn as balls and sticks with the edges of its unit cell. The
 *  file gives some atoms and the symmetry operations that make the others:
 *   - a molecule is drawn whole, when its centre is in the cell;
 *   - what goes on without end (a salt, a metal, a framework) is cut at the
 *     cell, the atoms on a face being drawn on the opposite one too.
 *  The file has no bonds that could be relied on: two atoms are bonded when they
 *  are as close as their covalent radii allow.
 *
 *  A macromolecule is drawn as one tube per chain, through the alpha carbons of
 *  a protein or the C4' of a nucleic acid, and its ligands as balls and sticks.
 */

#include "mesh3d.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Elements                                                                  */
/* ------------------------------------------------------------------------- */

/* Covalent radii in 1/100 angstrom (Cordero et al., 2008), usual colours. */
static const struct { char name[3]; unsigned short radius; unsigned int color; } elements[] = {
	{"H", 31, 0xffffff}, {"He", 28, 0xd9ffff}, {"Li", 128, 0xcc80ff}, {"Be", 96, 0xc2ff00},
	{"B", 84, 0xffb5b5}, {"C", 76, 0x909090}, {"N", 71, 0x3050f8}, {"O", 66, 0xff0d0d},
	{"F", 57, 0x90e050}, {"Ne", 58, 0xb3e3f5}, {"Na", 166, 0xab5cf2}, {"Mg", 141, 0x8aff00},
	{"Al", 121, 0xbfa6a6}, {"Si", 111, 0xf0c8a0}, {"P", 107, 0xff8000}, {"S", 105, 0xffff30},
	{"Cl", 102, 0x1ff01f}, {"Ar", 106, 0x80d1e3}, {"K", 203, 0x8f40d4}, {"Ca", 176, 0x3dff00},
	{"Sc", 170, 0xe6e6e6}, {"Ti", 160, 0xbfc2c7}, {"V", 153, 0xa6a6ab}, {"Cr", 139, 0x8a99c7},
	{"Mn", 139, 0x9c7ac7}, {"Fe", 132, 0xe06633}, {"Co", 126, 0xf090a0}, {"Ni", 124, 0x50d050},
	{"Cu", 132, 0xc88033}, {"Zn", 122, 0x7d80b0}, {"Ga", 122, 0xc28f8f}, {"Ge", 120, 0x668f8f},
	{"As", 119, 0xbd80e3}, {"Se", 120, 0xffa100}, {"Br", 120, 0xa62929}, {"Kr", 116, 0x5cb8d1},
	{"Rb", 220, 0x702eb0}, {"Sr", 195, 0x00ff00}, {"Y", 190, 0x94ffff}, {"Zr", 175, 0x94e0e0},
	{"Nb", 164, 0x73c2c9}, {"Mo", 154, 0x54b5b5}, {"Tc", 147, 0x3b9e9e}, {"Ru", 146, 0x248f8f},
	{"Rh", 142, 0x0a7d8c}, {"Pd", 139, 0x006985}, {"Ag", 145, 0xc0c0c0}, {"Cd", 144, 0xffd98f},
	{"In", 142, 0xa67573}, {"Sn", 139, 0x668080}, {"Sb", 139, 0x9e63b5}, {"Te", 138, 0xd47a00},
	{"I", 139, 0x940094}, {"Xe", 140, 0x429eb0}, {"Cs", 244, 0x57178f}, {"Ba", 215, 0x00c900},
	{"La", 207, 0x70d4ff}, {"Ce", 204, 0xffffc7}, {"Pr", 203, 0xd9ffc7}, {"Nd", 201, 0xc7ffc7},
	{"Pm", 199, 0xa3ffc7}, {"Sm", 198, 0x8fffc7}, {"Eu", 198, 0x61ffc7}, {"Gd", 196, 0x45ffc7},
	{"Tb", 194, 0x30ffc7}, {"Dy", 192, 0x1fffc7}, {"Ho", 192, 0x00ff9c}, {"Er", 189, 0x00e675},
	{"Tm", 190, 0x00d452}, {"Yb", 187, 0x00bf38}, {"Lu", 187, 0x00ab24}, {"Hf", 175, 0x4dc2ff},
	{"Ta", 170, 0x4da6ff}, {"W", 162, 0x2194d6}, {"Re", 151, 0x267dab}, {"Os", 144, 0x266696},
	{"Ir", 141, 0x175487}, {"Pt", 136, 0xd0d0e0}, {"Au", 136, 0xffd123}, {"Hg", 132, 0xb8b8d0},
	{"Tl", 145, 0xa6544d}, {"Pb", 146, 0x575961}, {"Bi", 148, 0x9e4fb5}, {"Po", 140, 0xab5c00},
	{"At", 150, 0x754f45}, {"Rn", 150, 0x428296}, {"Fr", 260, 0x420066}, {"Ra", 221, 0x007d00},
	{"Ac", 215, 0x70abfa}, {"Th", 206, 0x00baff}, {"Pa", 200, 0x00a1ff}, {"U", 196, 0x008fff},
	{"Np", 190, 0x0080ff}, {"Pu", 187, 0x006bff}, {"Am", 180, 0x545cf2}, {"Cm", 169, 0x785ce3}};
#define NUM_ELEMENTS (sizeof(elements) / sizeof(elements[0]))
#define EL_H 0
#define EL_O 7

static char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}

static char lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static int is_alpha(char c)
{
	c = upper(c);
	return c >= 'A' && c <= 'Z';
}

static int find_element(char a, char b)
{
	size_t i;
	for (i = 0; i < NUM_ELEMENTS; i++)
		if (elements[i].name[0] == upper(a) && elements[i].name[1] == lower(b))
			return (int)i;
	return -1;
}

/* From a type ("Fe3+", "CL") or, less sure, from the name of an atom ("Fe1",
 * "C12A", "OW"). */
static int element_of(const char *s, size_t n, int is_type)
{
	int e;
	while (n && !is_alpha(*s))
	{
		s++;
		n--;
	}
	if (!n)
		return -1;
	if (n >= 3 && upper(s[0]) == 'W' && lower(s[1]) == 'a' && lower(s[2]) == 't')
		return EL_O;
	if (n >= 2 && is_alpha(s[1]) &&
	    (is_type || s[1] >= 'a' || (upper(s[0]) == 'C' && s[1] == 'L') || (upper(s[0]) == 'B' && s[1] == 'R')))
	{
		e = find_element(s[0], s[1]);
		if (e >= 0)
			return e;
	}
	if (upper(s[0]) == 'D')
		return EL_H;
	e = find_element(s[0], 0);
	return e < 0 && n >= 2 && is_alpha(s[1]) ? find_element(s[0], s[1]) : e;
}

/* Those that make salts and metals rather than molecules. */
static int is_metal(int e)
{
	const int z = e + 1;
	return z == 3 || z == 4 || (z >= 11 && z <= 13) || (z >= 19 && z <= 31) || (z >= 37 && z <= 50) ||
	       (z >= 55 && z <= 84) || z >= 87;
}

/* ------------------------------------------------------------------------- */
/* The text                                                                  */
/* ------------------------------------------------------------------------- */

typedef enum { TOK_END = 0, TOK_TAG, TOK_VALUE, TOK_LOOP, TOK_DATA, TOK_OTHER } TokenType;

typedef struct
{
	const char *s;
	size_t n;
	int quoted;
} Token;

typedef struct
{
	const char *start, *p, *end;
} Lexer;

static int is_blank(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* s, of n characters, starts with a word in small letters. */
static int starts(const char *s, size_t n, const char *word)
{
	size_t i;
	for (i = 0; word[i]; i++)
		if (i >= n || lower(s[i]) != word[i])
			return 0;
	return 1;
}

static int same(const Token *t, const char *word)
{
	return t->n == strlen(word) && starts(t->s, t->n, word);
}

static TokenType next_token(Lexer *l, Token *t)
{
	const char *p = l->p, *end = l->end;
	for (;;)
	{
		while (p < end && is_blank(*p))
			p++;
		if (p >= end || *p != '#')
			break;
		while (p < end && *p != '\n' && *p != '\r')
			p++;
	}
	t->s = p;
	t->n = 0;
	t->quoted = 0;
	if (p >= end)
	{
		l->p = end;
		return TOK_END;
	}
	if (*p == ';' && (p == l->start || p[-1] == '\n' || p[-1] == '\r'))
	{
		/* up to a line that starts with a semicolon */
		t->s = ++p;
		while (p < end && !(*p == ';' && (p[-1] == '\n' || p[-1] == '\r')))
			p++;
		t->n = (size_t)(p - t->s);
		t->quoted = 1;
		l->p = p < end ? p + 1 : end;
		return TOK_VALUE;
	}
	if (*p == '\'' || *p == '"')
	{
		const char q = *p++;
		t->s = p;
		t->quoted = 1;
		if (end - p >= 2 && p[0] == q && p[1] == q)
		{
			/* CIF 2: three quotes, for a text of several lines */
			t->s = p += 2;
			while (p < end && !(end - p >= 3 && p[0] == q && p[1] == q && p[2] == q))
				p++;
			t->n = (size_t)(p - t->s);
			l->p = p < end ? p + 3 : end;
			return TOK_VALUE;
		}
		/* a quote inside a word does not end the text */
		while (p < end && *p != '\n' && *p != '\r' && !(*p == q && (p + 1 >= end || is_blank(p[1]))))
			p++;
		t->n = (size_t)(p - t->s);
		l->p = p < end && *p == q ? p + 1 : p;
		return TOK_VALUE;
	}
	while (p < end && !is_blank(*p))
		p++;
	t->n = (size_t)(p - t->s);
	l->p = p;
	if (*t->s == '_')
		return TOK_TAG;
	if (starts(t->s, t->n, "data_"))
		return TOK_DATA;
	if (same(t, "loop_"))
		return TOK_LOOP;
	if (starts(t->s, t->n, "save_") || same(t, "global_") || same(t, "stop_"))
		return TOK_OTHER;
	return TOK_VALUE;
}

/* A number, its uncertainty in brackets left out. */
static int number_of(const Token *t, double *v)
{
	const char *p = t->s;
	return t->n && mesh_number(&p, t->s + t->n, v) && fabs(*v) < 1e6;
}

static int is_unknown(const Token *t)
{
	return !t->n || (!t->quoted && t->n == 1 && (*t->s == '.' || *t->s == '?'));
}

static int same_token(const Token *a, const Token *b)
{
	return a->n == b->n && (!a->n || memcmp(a->s, b->s, a->n) == 0);
}

/* ------------------------------------------------------------------------- */
/* What is read                                                              */
/* ------------------------------------------------------------------------- */

/* The columns of the tables of atoms and of symmetry operations. A tag of the
 * newer dictionaries has a dot where the older ones have an underscore. */
enum
{
	COL_FX = 0, COL_FY, COL_FZ, COL_X, COL_Y, COL_Z, COL_X2, COL_Y2, COL_Z2,
	COL_TYPE, COL_LABEL, COL_OCC, COL_DISORDER, COL_CALC,
	COL_GROUP, COL_NAME, COL_COMP, COL_CHAIN, COL_SEQ, COL_AUTH_SEQ, COL_ALT, COL_MODEL,
	COL_SYMOP, COL_COUNT
};

static const struct { const char *tag; int col; } columns[] = {
	{"_atom_site_fract_x", COL_FX}, {"_atom_site_fract_y", COL_FY}, {"_atom_site_fract_z", COL_FZ},
	{"_atom_site_cartn_x", COL_X}, {"_atom_site_cartn_y", COL_Y}, {"_atom_site_cartn_z", COL_Z},
	{"_atom_site_type_symbol", COL_TYPE}, {"_atom_site_label", COL_LABEL}, {"_atom_site_occupancy", COL_OCC},
	{"_atom_site_disorder_group", COL_DISORDER}, {"_atom_site_calc_flag", COL_CALC},
	{"_atom_site_group_pdb", COL_GROUP}, {"_atom_site_label_atom_id", COL_NAME}, {"_atom_site_label_comp_id", COL_COMP},
	{"_atom_site_label_asym_id", COL_CHAIN}, {"_atom_site_label_seq_id", COL_SEQ}, {"_atom_site_auth_seq_id", COL_AUTH_SEQ},
	{"_atom_site_label_alt_id", COL_ALT}, {"_atom_site_pdbx_pdb_model_num", COL_MODEL},
	{"_chem_comp_atom_pdbx_model_cartn_x_ideal", COL_X}, {"_chem_comp_atom_pdbx_model_cartn_y_ideal", COL_Y},
	{"_chem_comp_atom_pdbx_model_cartn_z_ideal", COL_Z}, {"_chem_comp_atom_model_cartn_x", COL_X2},
	{"_chem_comp_atom_model_cartn_y", COL_Y2}, {"_chem_comp_atom_model_cartn_z", COL_Z2},
	{"_chem_comp_atom_type_symbol", COL_TYPE}, {"_chem_comp_atom_atom_id", COL_LABEL},
	{"_symmetry_equiv_pos_as_xyz", COL_SYMOP}, {"_space_group_symop_operation_xyz", COL_SYMOP}};

typedef struct
{
	double r[3][3], t[3];
} SymOp;

/* An atom of the file: in fractions of the cell for a crystal, in angstroms
 * otherwise. */
typedef struct
{
	double p[3];
	double occ;
	int el;
} Site;

/* A point of the tube of a chain. */
typedef struct
{
	float p[3];
	int chain, nucleic;
} Trace;

typedef struct
{
	double cell[6];
	int have_cell;              /* a bit per value */
	int symmetric;              /* the file names a space group other than P1 */
	SymOp *op;
	size_t nop, cop;
	Site *site;
	size_t nsite, csite;
	Site *polymer;              /* the atoms of the chains of a macromolecule */
	size_t npolymer, cpolymer;
	Trace *trace;
	size_t ntrace, ctrace;
	int fractional, cartesian;
	/* the residue being read */
	Token model, chain, seq, comp, alt;
	int nchain;
} Cif;

/* "-x+1/2, y, 1/2-z" */
static int parse_symop(const Token *t, SymOp *op)
{
	const char *p = t->s, *end = t->s + t->n;
	int row = 0, terms = 0, i;
	memset(op, 0, sizeof(*op));
	for (;;)
	{
		double v = 1, sign = 1;
		int number = 0;
		while (p < end && is_blank(*p))
			p++;
		if (p >= end || *p == ',')
		{
			if (!terms)
				return 0;
			row++;
			terms = 0;
			if (p >= end || row == 3)
				break;
			p++;
			continue;
		}
		if (*p == '+' || *p == '-')
		{
			sign = *p++ == '-' ? -1 : 1;
			while (p < end && is_blank(*p))
				p++;
		}
		if (p < end && ((*p >= '0' && *p <= '9') || *p == '.'))
		{
			double d;
			if (!mesh_number(&p, end, &v))
				return 0;
			number = 1;
			if (p < end && *p == '/')
			{
				p++;
				if (!mesh_number(&p, end, &d) || d == 0)
					return 0;
				v /= d;
			}
			if (p < end && *p == '*')
				p++;
		}
		if (p < end && lower(*p) >= 'x' && lower(*p) <= 'z')
			op->r[row][lower(*p++) - 'x'] += sign * v;
		else if (number)
			op->t[row] += sign * v;
		else
			return 0;
		terms++;
	}
	if (row != 3)
		return 0;
	for (row = 0; row < 3; row++)
		for (i = 0; i < 3; i++)
			if (fabs(op->r[row][i]) > 4 || fabs(op->t[row]) > 1000)
				return 0;
	return 1;
}

static int add_site(Site **array, size_t *n, size_t *cap, const double p[3], int el, double occ)
{
	int err = mesh_grow((void **)array, cap, *n, 1, sizeof(Site));
	if (err != MESH_OK)
		return err;
	memcpy((*array)[*n].p, p, sizeof((*array)[*n].p));
	(*array)[*n].el = el;
	(*array)[(*n)++].occ = occ;
	return MESH_OK;
}

static int three_numbers(const Token *row, int col, double v[3])
{
	return number_of(&row[col], &v[0]) && number_of(&row[col + 1], &v[1]) && number_of(&row[col + 2], &v[2]);
}

/* An atom of a macromolecule. */
static int add_macro_atom(Cif *c, const Token *row, const double p[3], int el)
{
	const Token *seq = is_unknown(&row[COL_SEQ]) ? &row[COL_AUTH_SEQ] : &row[COL_SEQ];
	const int polymer = same(&row[COL_GROUP], "atom") || !is_unknown(&row[COL_SEQ]);
	int nucleic, err;
	if (!c->nsite && !c->npolymer)
		c->model = row[COL_MODEL];
	if (!same_token(&c->model, &row[COL_MODEL]))
		return MESH_OK;
	if (same(&row[COL_COMP], "hoh") || same(&row[COL_COMP], "dod") || same(&row[COL_COMP], "wat"))
		return MESH_OK;
	if (!c->nchain || !same_token(&c->chain, &row[COL_CHAIN]))
	{
		c->nchain++;
		c->chain = row[COL_CHAIN];
		c->seq.n = c->comp.n = c->alt.n = 0;
	}
	if (!same_token(&c->seq, seq) || !same_token(&c->comp, &row[COL_COMP]))
	{
		/* one residue at the same place as another: the first is kept */
		if (polymer && c->seq.n && same_token(&c->seq, seq) && !is_unknown(&row[COL_ALT]) && c->alt.n)
			return MESH_OK;
		c->seq = *seq;
		c->comp = row[COL_COMP];
		c->alt.n = 0;
	}
	/* of the places that an atom may have, the first one */
	if (!is_unknown(&row[COL_ALT]))
	{
		if (!c->alt.n)
			c->alt = row[COL_ALT];
		else if (!same_token(&c->alt, &row[COL_ALT]))
			return MESH_OK;
	}
	if (!polymer)
		return add_site(&c->site, &c->nsite, &c->csite, p, el, 1);
	err = add_site(&c->polymer, &c->npolymer, &c->cpolymer, p, el, 1);
	nucleic = same(&row[COL_NAME], "c4'") || same(&row[COL_NAME], "c4*");
	if (err == MESH_OK && (nucleic || (same(&row[COL_NAME], "ca") && elements[el].name[0] == 'C' && !elements[el].name[1])))
	{
		Trace *t;
		err = mesh_grow((void **)&c->trace, &c->ctrace, c->ntrace, 1, sizeof(Trace));
		if (err != MESH_OK)
			return err;
		t = &c->trace[c->ntrace++];
		t->p[0] = (float)p[0];
		t->p[1] = (float)p[1];
		t->p[2] = (float)p[2];
		t->chain = c->nchain;
		t->nucleic = nucleic;
	}
	return err;
}

/* A row of a table; the columns that it does not have are empty. */
static int add_row(Cif *c, const Token *row)
{
	double p[3], occ = 1;
	int el;
	if (!is_unknown(&row[COL_SYMOP]))
	{
		int err = mesh_grow((void **)&c->op, &c->cop, c->nop, 1, sizeof(SymOp));
		if (err != MESH_OK)
			return err;
		if (!parse_symop(&row[COL_SYMOP], &c->op[c->nop]))
			return MESH_ERR_BITSTREAM;
		if (++c->nop > 192)
			return MESH_ERR_BITSTREAM;
		return MESH_OK;
	}
	if (same(&row[COL_CALC], "dum"))
		return MESH_OK;
	el = is_unknown(&row[COL_TYPE]) ? -1 : element_of(row[COL_TYPE].s, row[COL_TYPE].n, 1);
	if (el < 0)
		el = element_of(row[COL_LABEL].s, row[COL_LABEL].n, 0);
	if (el < 0 && row[COL_NAME].n)
		el = element_of(row[COL_NAME].s, row[COL_NAME].n, 0);
	if (el < 0)
		return MESH_OK;
	if (row[COL_COMP].n && three_numbers(row, COL_X, p))
	{
		c->cartesian = 1;
		return add_macro_atom(c, row, p, el);
	}
	/* of an atom that may be in several places, the first set of places */
	if (!is_unknown(&row[COL_DISORDER]) && !same(&row[COL_DISORDER], "1") && !same(&row[COL_DISORDER], "-1"))
		return MESH_OK;
	if (number_of(&row[COL_OCC], &occ) && occ <= 0)
		return MESH_OK;
	if (!c->cartesian && three_numbers(row, COL_FX, p))
		c->fractional = 1;
	else if (!c->fractional && (three_numbers(row, COL_X, p) || three_numbers(row, COL_X2, p)))
		c->cartesian = 1;
	else
		return MESH_OK;
	return add_site(&c->site, &c->nsite, &c->csite, p, el, occ);
}

static int column_of(const Token *t)
{
	size_t i, k;
	for (i = 0; i < sizeof(columns) / sizeof(columns[0]); i++)
	{
		const char *tag = columns[i].tag;
		for (k = 0; k < t->n && tag[k] && (t->s[k] == '.' ? '_' : lower(t->s[k])) == tag[k]; k++)
			;
		if (k == t->n && !tag[k])
			return columns[i].col;
	}
	return -1;
}

static int tag_is(const Token *t, const char *tag)
{
	size_t k;
	for (k = 0; k < t->n && tag[k] && (t->s[k] == '.' ? '_' : lower(t->s[k])) == tag[k]; k++)
		;
	return k == t->n && !tag[k];
}

/* A value that is not in a table. */
static void read_item(Cif *c, const Token *tag, const Token *v)
{
	static const char *const cell[6] = {"_cell_length_a", "_cell_length_b", "_cell_length_c",
	                                    "_cell_angle_alpha", "_cell_angle_beta", "_cell_angle_gamma"};
	double d;
	int i;
	for (i = 0; i < 6; i++)
		if (tag_is(tag, cell[i]) && number_of(v, &d))
		{
			c->cell[i] = d;
			c->have_cell |= 1 << i;
		}
	if (is_unknown(v))
		return;
	if (tag_is(tag, "_symmetry_int_tables_number") || tag_is(tag, "_space_group_it_number"))
		c->symmetric |= number_of(v, &d) && d > 1;
	if (tag_is(tag, "_symmetry_space_group_name_h-m") || tag_is(tag, "_space_group_name_h-m_alt"))
	{
		char name[4];
		size_t k, n = 0;
		for (k = 0; k < v->n && n < 3; k++)
			if (!is_blank(v->s[k]))
				name[n++] = lower(v->s[k]);
		c->symmetric |= n && !(n == 2 && name[0] == 'p' && name[1] == '1');
	}
}

/* Up to the end of the first block that has atoms. */
static int read_cif(Cif *c, const unsigned char *data, size_t size)
{
	Lexer l;
	Token t, row[COL_COUNT], single[COL_COUNT];
	TokenType type;
	int *col = NULL, err = MESH_OK, have_single = 0;
	size_t ncol, ccol = 0, k;
	l.start = l.p = (const char *)data;
	l.end = l.start + size;
	if (size >= 3 && memcmp(data, "\xef\xbb\xbf", 3) == 0)
		l.start = l.p += 3;
	memset(single, 0, sizeof(single));
	type = next_token(&l, &t);
	if (type != TOK_DATA && type != TOK_OTHER)
		return MESH_ERR_BITSTREAM;
	while (type != TOK_END && err == MESH_OK)
	{
		if (type == TOK_DATA)
		{
			if (have_single)
				err = add_row(c, single);
			have_single = 0;
			memset(single, 0, sizeof(single));
			if (err != MESH_OK || c->nsite || c->npolymer)
				break;
			c->have_cell = c->symmetric = 0;
			c->nop = 0;
			type = next_token(&l, &t);
		}
		else if (type == TOK_TAG)
		{
			Token v;
			type = next_token(&l, &v);
			if (type != TOK_VALUE)
			{
				t = v;
				continue;
			}
			read_item(c, &t, &v);
			k = (size_t)column_of(&t);
			if (k < COL_COUNT)
			{
				single[k] = v;
				have_single = 1;
			}
			type = next_token(&l, &t);
		}
		else if (type == TOK_LOOP)
		{
			int wanted = 0;
			ncol = 0;
			while ((type = next_token(&l, &t)) == TOK_TAG)
			{
				err = mesh_grow((void **)&col, &ccol, ncol, 1, sizeof(int));
				if (err != MESH_OK)
					break;
				col[ncol] = column_of(&t);
				wanted |= col[ncol++] >= 0;
			}
			memset(row, 0, sizeof(row));
			for (k = 0; type == TOK_VALUE && err == MESH_OK; type = next_token(&l, &t))
			{
				if (!wanted)
					continue;
				if (col[k] >= 0)
					row[col[k]] = t;
				if (++k == ncol)
				{
					err = add_row(c, row);
					k = 0;
				}
			}
		}
		else
			type = next_token(&l, &t);
	}
	if (err == MESH_OK && have_single)
		err = add_row(c, single);
	free(col);
	return err;
}

/* ------------------------------------------------------------------------- */
/* Shapes                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct
{
	float (*v)[3];
	unsigned int (*t)[3];
	unsigned int nv, nt;
} Ball;

/* An icosahedron whose faces are cut in four, level times. */
static int make_ball(Ball *b, int level)
{
	static const float ico[12][3] = {
		{-.525731f, .850651f, 0}, {.525731f, .850651f, 0}, {-.525731f, -.850651f, 0}, {.525731f, -.850651f, 0},
		{0, -.525731f, .850651f}, {0, .525731f, .850651f}, {0, -.525731f, -.850651f}, {0, .525731f, -.850651f},
		{.850651f, 0, -.525731f}, {.850651f, 0, .525731f}, {-.850651f, 0, -.525731f}, {-.850651f, 0, .525731f}};
	static const unsigned char face[20][3] = {
		{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
		{3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
	const unsigned int max_t = 20u << (2 * level), max_v = (10u << (2 * level)) + 2;
	unsigned int i, j, k, n, (*mid)[3];
	int s;
	b->v = malloc(max_v * sizeof(*b->v));
	b->t = malloc(max_t * sizeof(*b->t));
	/* the edges of a level, with the vertex in the middle of each */
	mid = malloc((size_t)max_t * 3 / 2 * sizeof(*mid));
	if (!b->v || !b->t || !mid)
	{
		free(mid);
		return MESH_ERR_MEMORY;
	}
	memcpy(b->v, ico, sizeof(ico));
	b->nv = 12;
	b->nt = 20;
	for (i = 0; i < 20; i++)
		for (k = 0; k < 3; k++)
			b->t[i][k] = face[i][k];
	for (s = 0; s < level; s++)
	{
		unsigned int nmid = 0;
		n = b->nt;
		for (i = 0; i < n; i++)
		{
			unsigned int c[3], m[3];
			for (k = 0; k < 3; k++)
				c[k] = b->t[i][k];
			for (k = 0; k < 3; k++)
			{
				const unsigned int from = c[k] < c[(k + 1) % 3] ? c[k] : c[(k + 1) % 3];
				const unsigned int to = c[k] < c[(k + 1) % 3] ? c[(k + 1) % 3] : c[k];
				for (j = 0; j < nmid && !(mid[j][0] == from && mid[j][1] == to); j++)
					;
				if (j == nmid)
				{
					float *v = b->v[b->nv], len;
					int a;
					for (a = 0; a < 3; a++)
						v[a] = b->v[from][a] + b->v[to][a];
					len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
					for (a = 0; a < 3; a++)
						v[a] /= len;
					mid[nmid][0] = from;
					mid[nmid][1] = to;
					mid[nmid++][2] = b->nv++;
				}
				m[k] = mid[j][2];
			}
			for (k = 0; k < 3; k++)
			{
				b->t[b->nt][0] = c[k];
				b->t[b->nt][1] = m[k];
				b->t[b->nt++][2] = m[(k + 2) % 3];
				b->t[i][k] = m[k];
			}
		}
	}
	free(mid);
	return MESH_OK;
}

static void set_vertex(MeshVertex *v, const double p[3], const double n[3], unsigned int color)
{
	int k;
	for (k = 0; k < 3; k++)
	{
		v->p[k] = (float)p[k];
		v->n[k] = (float)n[k];
	}
	v->t[0] = v->t[1] = 0;
	v->c[0] = (unsigned char)(color >> 16);
	v->c[1] = (unsigned char)(color >> 8);
	v->c[2] = (unsigned char)color;
	v->c[3] = 255;
}

static int add_ball(Mesh *m, const Ball *b, const double p[3], double radius, unsigned int color)
{
	const size_t first = m->nv;
	MeshVertex *v;
	unsigned int i;
	int k, err = mesh_add_vertices(m, b->nv, &v);
	for (i = 0; err == MESH_OK && i < b->nv; i++)
	{
		double q[3], n[3];
		for (k = 0; k < 3; k++)
		{
			n[k] = b->v[i][k];
			q[k] = p[k] + radius * n[k];
		}
		set_vertex(&v[i], q, n, color);
	}
	for (i = 0; err == MESH_OK && i < b->nt; i++)
		err = mesh_add_triangle(m, first + b->t[i][0], first + b->t[i][1], first + b->t[i][2], 0);
	return err;
}

static void cross(const double a[3], const double b[3], double r[3])
{
	r[0] = a[1] * b[2] - a[2] * b[1];
	r[1] = a[2] * b[0] - a[0] * b[2];
	r[2] = a[0] * b[1] - a[1] * b[0];
}

static double unit(double v[3])
{
	const double len = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (len > 0)
	{
		v[0] /= len;
		v[1] /= len;
		v[2] /= len;
	}
	return len;
}

/* A unit vector square to d. */
static void any_side(const double d[3], double u[3])
{
	double axis[3] = {0, 0, 0};
	axis[fabs(d[0]) < fabs(d[1]) ? (fabs(d[0]) < fabs(d[2]) ? 0 : 2) : (fabs(d[1]) < fabs(d[2]) ? 1 : 2)] = 1;
	cross(d, axis, u);
	unit(u);
}

/* The sides of a cylinder, without ends. */
static int add_stick(Mesh *m, const double a[3], const double b[3], double radius, int sides, unsigned int color)
{
	const size_t first = m->nv;
	double d[3], u[3], w[3];
	MeshVertex *v;
	int i, k, err;
	for (k = 0; k < 3; k++)
		d[k] = b[k] - a[k];
	if (unit(d) <= 0)
		return MESH_OK;
	any_side(d, u);
	cross(d, u, w);
	err = mesh_add_vertices(m, (size_t)sides * 2, &v);
	for (i = 0; err == MESH_OK && i < sides; i++)
	{
		const double angle = 6.283185307179586 * i / sides, c = cos(angle), s = sin(angle);
		double p[3], q[3], n[3];
		for (k = 0; k < 3; k++)
		{
			n[k] = c * u[k] + s * w[k];
			p[k] = a[k] + radius * n[k];
			q[k] = b[k] + radius * n[k];
		}
		set_vertex(&v[2 * i], p, n, color);
		set_vertex(&v[2 * i + 1], q, n, color);
	}
	for (i = 0; err == MESH_OK && i < sides; i++)
	{
		const size_t p = first + 2 * (size_t)i, q = first + 2 * (size_t)((i + 1) % sides);
		err = mesh_add_triangle(m, p, q, q + 1, 0);
		if (err == MESH_OK)
			err = mesh_add_triangle(m, p, q + 1, p + 1, 0);
	}
	return err;
}

/* ------------------------------------------------------------------------- */
/* Atoms and bonds                                                           */
/* ------------------------------------------------------------------------- */

/* The most atoms that are drawn, and the most pairs that are looked at. */
#define MAX_ATOMS 200000
#define MAX_PAIRS 400000000.0
#define MAX_BONDS 24          /* of one atom */

typedef struct
{
	double p[3];            /* fractions of the cell, 0 to 1 but for the rounding on a face */
	double occ;
	int el, site;
	int dead;
	int nbond;
	/* when it belongs to a molecule: which, and the cell where it is in it */
	int group, at[3];
} Atom;

/* From the atom i to the atom j, off cells further. */
typedef struct
{
	int i, j, off[3];
} Bond;

typedef struct
{
	double m[3][3];         /* cell to angstroms, by columns */
	double height[3];       /* between two opposite faces */
	Atom *atom;
	size_t n;
	Bond *bond;
	size_t nbond, cbond;
	int nonmetal;
} Crystal;

static void to_space(const Crystal *x, const double f[3], double p[3])
{
	int k;
	for (k = 0; k < 3; k++)
		p[k] = x->m[k][0] * f[0] + x->m[k][1] * f[1] + x->m[k][2] * f[2];
}

static int set_cell(Crystal *x, const double cell[6])
{
	const double deg = 0.017453292519943295;
	const double ca = cos(cell[3] * deg), cb = cos(cell[4] * deg), cg = cos(cell[5] * deg), sg = sin(cell[5] * deg);
	double cy, cz;
	int k;
	for (k = 0; k < 3; k++)
		if (!(cell[k] >= 0.5 && cell[k] <= 1e5) || !(cell[k + 3] >= 5 && cell[k + 3] <= 175))
			return MESH_ERR_BITSTREAM;
	cy = (ca - cb * cg) / sg;
	cz = 1 - cb * cb - cy * cy;
	if (cz < 1e-4)
		return MESH_ERR_BITSTREAM;
	cz = sqrt(cz);
	memset(x->m, 0, sizeof(x->m));
	x->m[0][0] = cell[0];
	x->m[0][1] = cell[1] * cg;
	x->m[1][1] = cell[1] * sg;
	x->m[0][2] = cell[2] * cb;
	x->m[1][2] = cell[2] * cy;
	x->m[2][2] = cell[2] * cz;
	for (k = 0; k < 3; k++)
	{
		double a[3], b[3], n[3];
		int i;
		for (i = 0; i < 3; i++)
		{
			a[i] = x->m[i][(k + 1) % 3];
			b[i] = x->m[i][(k + 2) % 3];
		}
		cross(a, b, n);
		unit(n);
		x->height[k] = fabs(n[0] * x->m[0][k] + n[1] * x->m[1][k] + n[2] * x->m[2][k]);
	}
	return MESH_OK;
}

/* Two atoms at a distance d are bonded. */
static int bonded(const Crystal *x, int a, int b, double d)
{
	const double r = (elements[a].radius + elements[b].radius) / 100.;
	if (d < 0.55 * r)
		return 0;
	/* in a compound, the metals are held by the others */
	if (x->nonmetal && is_metal(a) && is_metal(b))
		return 0;
	return d <= r + (a == EL_H || b == EL_H ? 0.2 : 0.3);
}

/* Looks at the pairs of atoms closer than reach: the atoms in the same place
 * (merge) or those that are bonded. The cell is cut in boxes. */
static int look_at_pairs(Crystal *x, double reach, int merge)
{
	int nb[3], far[3], k, d[3], err = MESH_OK;
	int *head, *next, *where;
	size_t i, boxes;
	double work = 0;
	for (k = 0; k < 3; k++)
	{
		const double n = floor(x->height[k] / (reach + 0.05));
		nb[k] = n < 1 ? 1 : n > 64 ? 64 : (int)n;
		far[k] = (int)ceil((reach + 0.05) * nb[k] / x->height[k]);
		if (far[k] < 1)
			far[k] = 1;
	}
	boxes = (size_t)nb[0] * nb[1] * nb[2];
	head = malloc(boxes * sizeof(int));
	next = malloc((x->n + 1) * sizeof(int));
	where = malloc((x->n + 1) * 3 * sizeof(int));
	if (!head || !next || !where)
		err = MESH_ERR_MEMORY;
	for (i = 0; err == MESH_OK && i < boxes; i++)
		head[i] = -1;
	for (i = x->n; err == MESH_OK && i-- > 0;)
	{
		size_t box = 0;
		if (x->atom[i].dead)
			continue;
		for (k = 0; k < 3; k++)
		{
			int b = (int)(x->atom[i].p[k] * nb[k]);
			b = b < 0 ? 0 : b >= nb[k] ? nb[k] - 1 : b;
			where[3 * i + k] = b;
			box = box * (size_t)nb[k] + (size_t)b;
		}
		next[i] = head[box];
		head[box] = (int)i;
	}
	for (i = 0; err == MESH_OK && i < x->n; i++)
	{
		Atom *a = &x->atom[i];
		if (a->dead)
			continue;
		work += (2. * far[0] + 1) * (2. * far[1] + 1) * (2. * far[2] + 1);
		if (work > MAX_PAIRS)
			err = MESH_ERR_VARIANT;
		for (d[0] = -far[0]; err == MESH_OK && d[0] <= far[0]; d[0]++)
			for (d[1] = -far[1]; err == MESH_OK && d[1] <= far[1]; d[1]++)
				for (d[2] = -far[2]; err == MESH_OK && d[2] <= far[2]; d[2]++)
				{
					int off[3], j;
					size_t box = 0;
					for (k = 0; k < 3; k++)
					{
						const int b = where[3 * i + k] + d[k];
						off[k] = b >= 0 ? b / nb[k] : -((nb[k] - 1 - b) / nb[k]);
						box = box * (size_t)nb[k] + (size_t)(b - off[k] * nb[k]);
					}
					for (j = head[box]; j >= 0; j = next[j])
					{
						Atom *b = &x->atom[j];
						double f[3], p[3], dist;
						if (++work > MAX_PAIRS)
						{
							err = MESH_ERR_VARIANT;
							break;
						}
						/* each pair once */
						if ((size_t)j < i || b->dead)
							continue;
						if ((size_t)j == i && (off[0] < 0 || (!off[0] && (off[1] < 0 || (!off[1] && off[2] <= 0)))))
							continue;
						for (k = 0; k < 3; k++)
							f[k] = b->p[k] + off[k] - a->p[k];
						to_space(x, f, p);
						dist = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
						if (dist > reach)
							continue;
						if (merge)
						{
							/* one place shared by several atoms: the most frequent one */
							if ((size_t)j == i)
								continue;
							if (b->occ > a->occ)
							{
								a->dead = 1;
								break;
							}
							b->dead = 1;
						}
						else if (bonded(x, a->el, b->el, dist) && a->nbond < MAX_BONDS && b->nbond < MAX_BONDS)
						{
							Bond *q;
							err = mesh_grow((void **)&x->bond, &x->cbond, x->nbond, 1, sizeof(Bond));
							if (err != MESH_OK)
								break;
							q = &x->bond[x->nbond++];
							q->i = (int)i;
							q->j = j;
							memcpy(q->off, off, sizeof(off));
							a->nbond++;
							b->nbond++;
						}
					}
					if (a->dead)
					{
						/* nothing else to look at from it */
						d[0] = far[0];
						d[1] = far[1];
						break;
					}
				}
	}
	free(head);
	free(next);
	free(where);
	return err;
}

/* All the atoms of the cell, from those of the file. */
static int fill_cell(Crystal *x, const Cif *c)
{
	static const SymOp identity = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0, 0, 0}};
	const SymOp *op = c->nop ? c->op : &identity;
	const size_t nop = c->nop ? c->nop : 1;
	size_t i, j, first;
	int k;
	if (c->nsite > MAX_ATOMS)
		return MESH_ERR_VARIANT;
	x->atom = malloc(MAX_ATOMS * sizeof(Atom));
	if (!x->atom)
		return MESH_ERR_MEMORY;
	for (i = 0; i < c->nsite; i++)
	{
		first = x->n;
		for (j = 0; j < nop; j++)
		{
			Atom a;
			size_t q;
			memset(&a, 0, sizeof(a));
			for (k = 0; k < 3; k++)
			{
				a.p[k] = op[j].t[k] + op[j].r[k][0] * c->site[i].p[0] + op[j].r[k][1] * c->site[i].p[1] + op[j].r[k][2] * c->site[i].p[2];
				a.p[k] -= floor(a.p[k]);
				/* on a face: a little before 1 is a little before 0 */
				if ((1 - a.p[k]) * x->height[k] < 0.02)
					a.p[k] -= 1;
			}
			/* an atom on an axis or a plane of symmetry is its own image */
			for (q = first; q < x->n; q++)
			{
				double f[3], p[3];
				for (k = 0; k < 3; k++)
				{
					f[k] = a.p[k] - x->atom[q].p[k];
					f[k] -= floor(f[k] + 0.5);
				}
				to_space(x, f, p);
				if (p[0] * p[0] + p[1] * p[1] + p[2] * p[2] < 0.2 * 0.2)
					break;
			}
			if (q < x->n)
				continue;
			if (x->n == MAX_ATOMS)
				return MESH_ERR_VARIANT;
			a.el = c->site[i].el;
			a.occ = c->site[i].occ;
			a.site = (int)i;
			x->atom[x->n++] = a;
		}
	}
	return MESH_OK;
}

/* Atoms in angstroms, not repeated: a cell of their own, with room around. */
static int fill_box(Crystal *x, const Site *site, size_t n, double min[3])
{
	double max[3], cell[6];
	size_t i;
	int k, err;
	if (!n)
		return MESH_OK;
	if (n > MAX_ATOMS)
		return MESH_ERR_VARIANT;
	for (k = 0; k < 3; k++)
	{
		min[k] = max[k] = site[0].p[k];
		for (i = 1; i < n; i++)
		{
			min[k] = site[i].p[k] < min[k] ? site[i].p[k] : min[k];
			max[k] = site[i].p[k] > max[k] ? site[i].p[k] : max[k];
		}
		cell[k] = max[k] - min[k] + 12;
		min[k] -= 6;
		cell[k + 3] = 90;
	}
	err = set_cell(x, cell);
	if (err != MESH_OK)
		return err;
	x->atom = calloc(n, sizeof(Atom));
	if (!x->atom)
		return MESH_ERR_MEMORY;
	x->n = n;
	for (i = 0; i < n; i++)
	{
		for (k = 0; k < 3; k++)
			x->atom[i].p[k] = (site[i].p[k] - min[k]) / cell[k];
		x->atom[i].el = site[i].el;
		x->atom[i].occ = site[i].occ;
	}
	return MESH_OK;
}

static int find_bonds(Crystal *x)
{
	double r = 0;
	size_t i;
	int err = look_at_pairs(x, 0.3, 1);
	if (err != MESH_OK)
		return err;
	for (i = 0; i < x->n; i++)
		if (!x->atom[i].dead)
		{
			const double e = elements[x->atom[i].el].radius / 100.;
			r = e > r ? e : r;
			x->nonmetal |= !is_metal(x->atom[i].el);
		}
	return look_at_pairs(x, 2 * r + 0.3, 0);
}

/* What is drawn. */
typedef struct
{
	double p[3];
	int el;
} Out;

typedef struct
{
	Out *atom;
	size_t n, cap;
	int (*bond)[2];
	size_t nbond, cbond;
} Picture;

static int out_atom(Picture *o, const Crystal *x, const double f[3], int el, int *index)
{
	int err = mesh_grow((void **)&o->atom, &o->cap, o->n, 1, sizeof(Out));
	if (err != MESH_OK)
		return err;
	if (o->n >= MAX_ATOMS)
		return MESH_ERR_VARIANT;
	to_space(x, f, o->atom[o->n].p);
	o->atom[o->n].el = el;
	*index = (int)o->n++;
	return MESH_OK;
}

static int out_bond(Picture *o, int a, int b)
{
	int err = mesh_grow((void **)&o->bond, &o->cbond, o->nbond, 1, sizeof(*o->bond));
	if (err != MESH_OK)
		return err;
	o->bond[o->nbond][0] = a;
	o->bond[o->nbond++][1] = b;
	return MESH_OK;
}

/* Sorts the atoms into molecules, and gives the atoms and the bonds to draw. */
static int gather(Crystal *x, Picture *o)
{
	int *first = calloc(x->n + 2, sizeof(int)), *link = malloc((2 * x->nbond + 1) * sizeof(int));
	int *queue = malloc((x->n + 1) * sizeof(int)), *index = malloc((x->n + 1) * 8 * sizeof(int));
	int err = MESH_OK, k, group = 0;
	size_t i, q;
	if (!first || !link || !queue || !index)
	{
		err = MESH_ERR_MEMORY;
		goto done;
	}
	/* the bonds of each atom; the second end of a bond has its number inverted */
	for (i = 0; i < x->nbond; i++)
	{
		first[x->bond[i].i + 2]++;
		first[x->bond[i].j + 2]++;
	}
	for (i = 2; i < x->n + 2; i++)
		first[i] += first[i - 1];
	for (i = 0; i < x->nbond; i++)
	{
		link[first[x->bond[i].i + 1]++] = (int)i;
		link[first[x->bond[i].j + 1]++] = ~(int)i;
	}
	for (i = 0; i < x->n * 8; i++)
		index[i] = -1;
	for (i = 0; i < x->n && err == MESH_OK; i++)
	{
		double mean[3] = {0, 0, 0};
		int endless = 0, count = 0;
		if (x->atom[i].dead || x->atom[i].group)
			continue;
		x->atom[i].group = ++group;
		queue[count++] = (int)i;
		for (q = 0; q < (size_t)count; q++)
		{
			const Atom *a = &x->atom[queue[q]];
			int l;
			for (l = first[queue[q]]; l < first[queue[q] + 1]; l++)
			{
				const int back = link[l] < 0;
				const Bond *b = &x->bond[back ? ~link[l] : link[l]];
				Atom *to = &x->atom[back ? b->i : b->j];
				int at[3];
				for (k = 0; k < 3; k++)
					at[k] = a->at[k] + (back ? -b->off[k] : b->off[k]);
				if (!to->group)
				{
					to->group = group;
					memcpy(to->at, at, sizeof(at));
					queue[count++] = back ? b->i : b->j;
				}
				else if (memcmp(to->at, at, sizeof(at)) != 0)
					endless = 1;   /* back to it, in another cell */
			}
		}
		if (count == 1)
			endless = 1;
		if (!endless)
		{
			for (q = 0; q < (size_t)count; q++)
				for (k = 0; k < 3; k++)
					mean[k] += (x->atom[queue[q]].p[k] + x->atom[queue[q]].at[k]) / count;
			for (k = 0; k < 3; k++)
				mean[k] = floor(mean[k] + 1e-4);
		}
		for (q = 0; q < (size_t)count && err == MESH_OK; q++)
		{
			const Atom *a = &x->atom[queue[q]];
			double f[3];
			int bits;
			if (!endless)
			{
				for (k = 0; k < 3; k++)
					f[k] = a->p[k] + a->at[k] - mean[k];
				err = out_atom(o, x, f, a->el, &index[8 * (size_t)queue[q]]);
				continue;
			}
			for (bits = 0; bits < 8 && err == MESH_OK; bits++)
			{
				for (k = 0; k < 3; k++)
				{
					f[k] = a->p[k];
					if (bits >> k & 1)
					{
						if (a->p[k] * x->height[k] > 0.02)
							break;
						f[k] += 1;
					}
				}
				if (k == 3)
					err = out_atom(o, x, f, a->el, &index[8 * (size_t)queue[q] + (size_t)bits]);
			}
		}
		for (q = 0; q < (size_t)count && err == MESH_OK; q++)
		{
			int l;
			for (l = first[queue[q]]; l < first[queue[q] + 1] && err == MESH_OK; l++)
			{
				const Bond *b;
				int bits;
				if (link[l] < 0)
					continue;
				b = &x->bond[link[l]];
				if (!endless)
				{
					err = out_bond(o, index[8 * (size_t)b->i], index[8 * (size_t)b->j]);
					continue;
				}
				for (bits = 0; bits < 8 && err == MESH_OK; bits++)
				{
					int to = 0;
					for (k = 0; k < 3; k++)
					{
						const int cell = (bits >> k & 1) + b->off[k];
						if (cell < 0 || cell > 1)
							break;
						to |= cell << k;
					}
					if (k == 3 && index[8 * (size_t)b->i + (size_t)bits] >= 0 && index[8 * (size_t)b->j + (size_t)to] >= 0)
						err = out_bond(o, index[8 * (size_t)b->i + (size_t)bits], index[8 * (size_t)b->j + (size_t)to]);
				}
			}
		}
	}
done:
	free(first);
	free(link);
	free(queue);
	free(index);
	return err;
}

static int draw_atoms(Mesh *m, const Picture *o, const double origin[3])
{
	const int level = o->n <= 300 ? 3 : o->n <= 3000 ? 2 : o->n <= 30000 ? 1 : 0;
	const int sides = level == 3 ? 16 : level == 2 ? 10 : level == 1 ? 6 : 4;
	Ball ball = {NULL, NULL, 0, 0};
	int err = make_ball(&ball, level), k;
	size_t i;
	for (i = 0; err == MESH_OK && i < o->n; i++)
	{
		double p[3];
		for (k = 0; k < 3; k++)
			p[k] = o->atom[i].p[k] + origin[k];
		err = add_ball(m, &ball, p, 0.1 + 0.3 * elements[o->atom[i].el].radius / 100., elements[o->atom[i].el].color);
	}
	/* each half of a bond has the colour of its atom */
	for (i = 0; err == MESH_OK && i < o->nbond; i++)
	{
		const Out *a = &o->atom[o->bond[i][0]], *b = &o->atom[o->bond[i][1]];
		double p[3], q[3], mid[3];
		for (k = 0; k < 3; k++)
		{
			p[k] = a->p[k] + origin[k];
			q[k] = b->p[k] + origin[k];
			mid[k] = (p[k] + q[k]) / 2;
		}
		err = add_stick(m, p, mid, 0.1, sides, elements[a->el].color);
		if (err == MESH_OK)
			err = add_stick(m, mid, q, 0.1, sides, elements[b->el].color);
	}
	free(ball.v);
	free(ball.t);
	return err;
}

static int draw_cell(Mesh *m, const Crystal *x)
{
	double diagonal[3], one[3] = {1, 1, 1}, radius;
	int i, k, err = MESH_OK;
	to_space(x, one, diagonal);
	radius = 0.0016 * unit(diagonal);
	radius = radius < 0.02 ? 0.02 : radius;
	for (i = 0; i < 12 && err == MESH_OK; i++)
	{
		double f[3], g[3], p[3], q[3];
		k = i / 4;
		f[k] = 0;
		g[k] = 1;
		f[(k + 1) % 3] = g[(k + 1) % 3] = i & 1;
		f[(k + 2) % 3] = g[(k + 2) % 3] = i >> 1 & 1;
		to_space(x, f, p);
		to_space(x, g, q);
		err = add_stick(m, p, q, radius, 6, 0x606060);
	}
	return err;
}

/* ------------------------------------------------------------------------- */
/* Chains                                                                    */
/* ------------------------------------------------------------------------- */

static const unsigned int chain_colors[] = {
	0x4c78b8, 0xe08a3c, 0x5aa65a, 0xc85250, 0x8d6bb8, 0x3aa6a0, 0xd9b23c, 0xd673a8, 0x8a6d55, 0x86b83a};

/* The curve from b to c, with a before and d after. */
static void curve(const float *a, const float *b, const float *c, const float *d, double t, double p[3], double dir[3])
{
	int k;
	for (k = 0; k < 3; k++)
	{
		const double c1 = (c[k] - a[k]) / 2., c2 = a[k] - 2.5 * b[k] + 2. * c[k] - d[k] / 2., c3 = (d[k] - a[k]) / 2. + 1.5 * (b[k] - c[k]);
		p[k] = b[k] + t * (c1 + t * (c2 + t * c3));
		dir[k] = c1 + t * (2 * c2 + t * 3 * c3);
	}
}

/* A tube through n points that follow each other. */
static int draw_tube(Mesh *m, const Trace *t, size_t n, int steps, int sides, unsigned int color)
{
	const double radius = t[0].nucleic ? 0.8 : 0.5;
	const size_t rings = (n - 1) * (size_t)steps + 1, first = m->nv;
	double u[3] = {0, 0, 0}, w[3];
	MeshVertex *v;
	size_t i;
	int s, k, err = mesh_add_vertices(m, rings * (size_t)sides + 2, &v);
	if (err != MESH_OK)
		return err;
	for (i = 0; i < rings; i++)
	{
		size_t at = i / (size_t)steps;
		double p[3], d[3], dot, step = (double)(i % (size_t)steps) / steps;
		if (at == n - 1)
		{
			at--;
			step = 1;
		}
		curve(t[at ? at - 1 : 0].p, t[at].p, t[at + 1].p, t[at + 2 < n ? at + 2 : n - 1].p, step, p, d);
		if (unit(d) <= 0)
			d[2] = 1;
		/* the frame of the ring before, turned as little as possible */
		dot = u[0] * d[0] + u[1] * d[1] + u[2] * d[2];
		for (k = 0; k < 3; k++)
			u[k] -= dot * d[k];
		if (unit(u) < 1e-3)
			any_side(d, u);
		cross(d, u, w);
		for (s = 0; s < sides; s++)
		{
			const double angle = 6.283185307179586 * s / sides, c = cos(angle), e = sin(angle);
			double q[3], nrm[3];
			for (k = 0; k < 3; k++)
			{
				nrm[k] = c * u[k] + e * w[k];
				q[k] = p[k] + radius * nrm[k];
			}
			set_vertex(&v[i * (size_t)sides + (size_t)s], q, nrm, color);
		}
		if (i == 0 || i == rings - 1)
		{
			/* the ends are closed */
			double nrm[3];
			for (k = 0; k < 3; k++)
				nrm[k] = i ? d[k] : -d[k];
			set_vertex(&v[rings * (size_t)sides + (i ? 1 : 0)], p, nrm, color);
		}
	}
	for (i = 0; i + 1 < rings && err == MESH_OK; i++)
		for (s = 0; s < sides && err == MESH_OK; s++)
		{
			const size_t a = first + i * (size_t)sides + (size_t)s, b = first + i * (size_t)sides + (size_t)((s + 1) % sides);
			err = mesh_add_triangle(m, a, b, b + (size_t)sides, 0);
			if (err == MESH_OK)
				err = mesh_add_triangle(m, a, b + (size_t)sides, a + (size_t)sides, 0);
		}
	for (s = 0; s < sides && err == MESH_OK; s++)
	{
		const size_t last = first + (rings - 1) * (size_t)sides, cap = first + rings * (size_t)sides;
		err = mesh_add_triangle(m, cap, first + (size_t)((s + 1) % sides), first + (size_t)s, 0);
		if (err == MESH_OK)
			err = mesh_add_triangle(m, cap + 1, last + (size_t)s, last + (size_t)((s + 1) % sides), 0);
	}
	return err;
}

static int follows(const Trace *a, const Trace *b)
{
	const double x = a->p[0] - b->p[0], y = a->p[1] - b->p[1], z = a->p[2] - b->p[2], max = a->nucleic ? 8.5 : 4.5;
	return a->chain == b->chain && a->nucleic == b->nucleic && x * x + y * y + z * z < max * max;
}

static int draw_chains(Mesh *m, const Cif *c)
{
	const int steps = c->ntrace <= 3000 ? 6 : c->ntrace <= 20000 ? 4 : 2, sides = c->ntrace <= 3000 ? 12 : c->ntrace <= 20000 ? 8 : 5;
	size_t i, j;
	int err = MESH_OK, color = -1, chain = 0;
	if (c->ntrace > 300000)
		return MESH_ERR_VARIANT;
	for (i = 0; i < c->ntrace && err == MESH_OK; i = j)
	{
		if (c->trace[i].chain != chain)
		{
			chain = c->trace[i].chain;
			color++;
		}
		for (j = i + 1; j < c->ntrace && follows(&c->trace[j - 1], &c->trace[j]); j++)
			;
		if (j - i > 1)
			err = draw_tube(m, &c->trace[i], j - i, steps, sides,
			                chain_colors[(size_t)color % (sizeof(chain_colors) / sizeof(chain_colors[0]))]);
	}
	return err;
}

/* ------------------------------------------------------------------------- */

int mesh_load_cif(Mesh *m, const unsigned char *data, size_t size)
{
	Cif c;
	Crystal x;
	Picture o;
	double origin[3] = {0, 0, 0};
	size_t i;
	int err, crystal, links = 0;
	memset(&c, 0, sizeof(c));
	memset(&x, 0, sizeof(x));
	memset(&o, 0, sizeof(o));
	err = read_cif(&c, data, size);
	crystal = c.fractional;
	if (err == MESH_OK && !c.nsite && !c.npolymer)
		err = MESH_ERR_EMPTY;
	if (err == MESH_OK && crystal)
	{
		if (c.have_cell != 63)
			err = MESH_ERR_BITSTREAM;
		else if (!c.nop && c.symmetric)
			err = MESH_ERR_VARIANT;   /* a part of the atoms, and no way to the others */
		if (err == MESH_OK)
			err = set_cell(&x, c.cell);
		if (err == MESH_OK)
			err = fill_cell(&x, &c);
	}
	else if (err == MESH_OK)
	{
		for (i = 1; i < c.ntrace; i++)
			links += follows(&c.trace[i - 1], &c.trace[i]);
		if (links)
			err = draw_chains(m, &c);
		else
			for (i = 0; i < c.npolymer && err == MESH_OK; i++)
				err = add_site(&c.site, &c.nsite, &c.csite, c.polymer[i].p, c.polymer[i].el, 1);
		if (err == MESH_OK)
			err = fill_box(&x, c.site, c.nsite, origin);
	}
	if (err == MESH_OK && x.n)
	{
		err = find_bonds(&x);
		if (err == MESH_OK)
			err = gather(&x, &o);
		if (err == MESH_OK)
			err = draw_atoms(m, &o, origin);
		if (err == MESH_OK && crystal)
			err = draw_cell(m, &x);
	}
	if (err == MESH_OK && !m->nt)
		err = MESH_ERR_EMPTY;
	m->z_up = 1;
	m->colored = 1;
	free(c.op);
	free(c.site);
	free(c.polymer);
	free(c.trace);
	free(x.atom);
	free(x.bond);
	free(o.atom);
	free(o.bond);
	return err;
}
