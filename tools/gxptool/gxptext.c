/*
 * gxptext.c - GXP programs as assembler text and back.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Text format (one item per line, ';' starts a comment):
 *
 *   .<header field> VALUE         every header field the layout does not
 *                                 derive (version, GUIDs, flags, register
 *                                 counts, buffer counts, ...), by the names
 *                                 in gxp.c's field table
 *   .vertex_varyings k=v ...      the varyings block (vertex programs)
 *   .fragment_varyings k=v ...    the varyings block (fragment programs)
 *   .input k=v ...                one fragment input descriptor
 *   .literal / .dep_sampler / .tb_dep_sampler / .container /
 *   .uniform_buffer k=v ...       one table entry each, in file order
 *   .param "name" k=v ...         one parameter
 *   .header_extra / .code_gap / .texture_query / .tail HEX...
 *                                 raw bytes, only written when they are not
 *                                 the usual zero padding
 *   .secondary  /  .primary       the instructions that follow go here
 *   <instruction>                 see usse.c; ".inst 0xHI 0xLO" for raw
 *
 * Offsets, counts and the size field are never written: the GXP writer
 * computes them from the layout.
 */
#include "gxptext.h"
#include "usse.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* ---- the varyings block as named fields ---- */

typedef struct {
	const char *name;
	uint8_t off, size, derived;
	const char *note;
} vfield;

static const vfield vtx_fields[] = {
	{ "attrib_pa_regs", 0, 8, 0, "bitmask of PA registers fed by vertex attributes" },
	{ "untyped_pa_regs", 8, 8, 0, "PA registers of __regformat attributes" },
	{ "outputs1", 16, 4, 0, "bits 0-7 clip, 8 psize, 9 fog, 10 color1, 11 color0; bit 12 and the top byte UNKNOWN" },
	{ "outputs2", 20, 4, 0, "3 bits per texcoord" },
	{ "texcoord_pack_format", 24, 4, 0, NULL },
	{ "semantic_index_offset", 28, 2, 0, NULL },
	{ "semantic_instance_offset", 30, 2, 0, NULL },
};

static const vfield frag_fields[] = {
	{ "unk0", 0, 8, 0, "UNKNOWN" },
	{ "output_reg", 8, 2, 0, "output register (sgxl)" },
	{ "output_type", 10, 1, 0, "parameter type of the colour output (1 = f16)" },
	{ "output_comps", 11, 1, 0, NULL },
	{ "input_count", 12, 2, 1, NULL },
	{ "texture_count", 14, 2, 0, "number of texture-reading inputs (sgxl; 1 on both texture samples)" },
	{ "input_desc_offset", 16, 4, 1, NULL },
};

#define NV(a) ((int)(sizeof(a) / sizeof((a)[0])))

static uint64_t rdn(const uint8_t *b, unsigned n)
{
	uint64_t v = 0;
	for (unsigned i = 0; i < n; i++)
		v |= (uint64_t)b[i] << (8 * i);
	return v;
}

static void wrn(uint8_t *b, unsigned n, uint64_t v)
{
	for (unsigned i = 0; i < n; i++)
		b[i] = (uint8_t)(v >> (8 * i));
}

static void pval(FILE *f, uint64_t v)
{
	if (v < 10)
		fprintf(f, "%llu", (unsigned long long)v);
	else
		fprintf(f, "0x%llx", (unsigned long long)v);
}

static const char *const cat_names[] = { "attribute", "uniform", "sampler", "aux_surface", "uniform_buffer" };
static const char *const type_names[] = { "f32", "f16", "c10", "u32", "s32", "u16", "s16", "u8", "s8", "aggregate" };

/* ---- layout numbers shared by both directions ---- */

static uint64_t varyings_end(const gxp_program *p)
{
	return GXP_HEADER_SIZE + p->header_extra_len + p->varyings_fixed_len +
	       (p->is_fragment ? 16ull * p->frag_input_count : 0);
}

static size_t default_gap(const gxp_program *p)
{
	uint64_t v_end = varyings_end(p), n = p->secondary_count;
	uint64_t prim = gxp_primary_offset(p);
	return prim < v_end + 8 * n ? 0 : (size_t)(prim - v_end - 8 * n);
}

static int all_zero(const uint8_t *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		if (b[i])
			return 0;
	return 1;
}

static void hexbytes(FILE *f, const char *dir, const uint8_t *b, size_t n)
{
	fprintf(f, "%s", dir);
	for (size_t i = 0; i < n; i++)
		fprintf(f, " %02x", b[i]);
	fprintf(f, "\n");
}

/* ---- program to text ---- */

static int code_to_text(FILE *f, const char *label, const uint64_t *c, uint32_t n)
{
	int raw = 0;
	char line[320];
	fprintf(f, "\n%s\n", label);
	for (uint32_t i = 0; i < n; i++) {
		if (!usse_disasm(c[i], line, sizeof(line)))
			raw++;
		fprintf(f, "\t%-60s ; %08x %08x\n", line, (unsigned)(c[i] >> 32), (unsigned)c[i]);
	}
	return raw;
}

int gxp_to_text(const gxp_program *p, FILE *f, const char *source_name)
{
	fprintf(f, "; %s, disassembled by gxptool\n", source_name ? source_name : "GXP program");
	fprintf(f, "; %s program. Offsets, counts and size are computed when assembling.\n\n",
	        p->is_fragment ? "fragment" : "vertex");

	for (int i = 0; i < H_FIELD_COUNT; i++) {
		const gxp_field_info *fi = &gxp_fields[i];
		if (fi->role == GXP_DERIVED || i == H_MAGIC)
			continue;
		fprintf(f, ".%-28s ", fi->name);
		pval(f, p->hdr[i]);
		if (fi->status == GXP_UNKNOWN)
			fprintf(f, "\t; UNKNOWN: %s", fi->note ? fi->note : "");
		else if (fi->status == GXP_NAMED)
			fprintf(f, "\t; named only%s%s", fi->note ? ": " : "", fi->note ? fi->note : "");
		fprintf(f, "\n");
	}
	if (p->header_extra_len)
		hexbytes(f, "\n.header_extra", p->header_extra, p->header_extra_len);

	const vfield *vf = p->is_fragment ? frag_fields : vtx_fields;
	int nvf = p->is_fragment ? NV(frag_fields) : NV(vtx_fields);
	fprintf(f, "\n.%s_varyings", p->is_fragment ? "fragment" : "vertex");
	if (!p->is_fragment && p->varyings_fixed_len == 28)
		fprintf(f, " size=28");
	for (int i = 0; i < nvf; i++) {
		if (vf[i].derived)
			continue;
		fprintf(f, " %s=", vf[i].name);
		pval(f, rdn(p->varyings_fixed + vf[i].off, vf[i].size));
	}
	fprintf(f, "\n");
	for (uint32_t i = 0; i < p->frag_input_count; i++) {
		const gxp_frag_input *in = &p->frag_inputs[i];
		fprintf(f, ".input input_word=0x%08x texture_index=", in->input_word);
		pval(f, in->texture_index);
		fprintf(f, " iterator_bits=");
		pval(f, in->iterator_bits);
		fprintf(f, " sampler_bits=0x%x\n", in->sampler_bits);
	}

	if (p->hdr[H_LITERAL_COUNT] || p->hdr[H_DEP_SAMPLER_COUNT] || p->hdr[H_TB_DEP_SAMPLER_COUNT] ||
	    p->hdr[H_CONTAINER_COUNT] || p->hdr[H_UNIFORM_BUFFER_COUNT])
		fprintf(f, "\n");
	for (uint32_t i = 0; i < p->hdr[H_LITERAL_COUNT]; i++)
		fprintf(f, ".literal offset=%u data=0x%08x\n", p->literals[i].offset, p->literals[i].data);
	for (uint32_t i = 0; i < p->hdr[H_DEP_SAMPLER_COUNT]; i++)
		fprintf(f, ".dep_sampler layout_offset=%u sa_offset=%u\n",
		        p->dep_samplers[i].resource_index_layout_offset, p->dep_samplers[i].sa_offset);
	for (uint32_t i = 0; i < p->hdr[H_TB_DEP_SAMPLER_COUNT]; i++)
		fprintf(f, ".tb_dep_sampler layout_offset=%u sa_offset=%u\n",
		        p->tb_dep_samplers[i].resource_index_layout_offset, p->tb_dep_samplers[i].sa_offset);
	for (uint32_t i = 0; i < p->hdr[H_CONTAINER_COUNT]; i++)
		fprintf(f, ".container index=%u src_offset=%u base_sa_offset=%u size_in_f32=%u\t; %s\n", p->containers[i].index,
		        p->containers[i].src_offset, p->containers[i].base_sa_offset, p->containers[i].size_in_f32,
		        p->containers[i].index == 14 ? "default uniforms" : p->containers[i].index == 19 ? "constant block" :
		        p->containers[i].index < 14 ? "uniform buffer" : "buffer index outside 0-14 and 19");
	for (uint32_t i = 0; i < p->hdr[H_UNIFORM_BUFFER_COUNT]; i++)
		fprintf(f, ".uniform_buffer reside_buffer=%u ldst_base_offset=%u ldst_base_value=0x%x\n",
		        p->uniform_buffers[i].reside_buffer, p->uniform_buffers[i].ldst_base_offset,
		        p->uniform_buffers[i].ldst_base_value);

	if (p->hdr[H_PARAMETER_COUNT])
		fprintf(f, "\n");
	for (uint32_t i = 0; i < p->hdr[H_PARAMETER_COUNT]; i++) {
		const gxp_param *q = &p->params[i];
		fprintf(f, ".param \"%s\" category=", q->name);
		if (q->category < NV(cat_names))
			fprintf(f, "%s", cat_names[q->category]);
		else
			fprintf(f, "%u", q->category);
		fprintf(f, " type=");
		if (q->type < NV(type_names))
			fprintf(f, "%s", type_names[q->type]);
		else
			fprintf(f, "%u", q->type);
		fprintf(f, " components=%u container=%u semantic=%u semantic_index=%u array_size=%u resource_index=%u\n",
		        q->component_count, q->container_index, q->semantic, q->semantic_index, q->array_size,
		        q->resource_index);
	}

	if (p->code_gap_len != default_gap(p) || !all_zero(p->code_gap, p->code_gap_len))
		hexbytes(f, "\n.code_gap", p->code_gap, p->code_gap_len);
	size_t want_tail = (4 - p->hdr[H_SIZE] % 4) % 4;
	if (p->texture_query_len)
		hexbytes(f, "\n.texture_query", p->texture_query, p->texture_query_len);
	if (p->tail_len != want_tail || !all_zero(p->tail, p->tail_len))
		hexbytes(f, "\n.tail", p->tail, p->tail_len);

	int raw = 0;
	if (p->secondary_count)
		raw += code_to_text(f, ".secondary", p->secondary, p->secondary_count);
	raw += code_to_text(f, ".primary", p->primary, p->primary_count);
	return raw;
}

/* ---- text to program ---- */

static int failf(char *err, size_t errlen, int line, const char *fmt, ...)
{
	char msg[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (line)
		snprintf(err, errlen, "line %d: %s", line, msg);
	else
		snprintf(err, errlen, "%s", msg);
	return -1;
}

/* grow an array to hold one more element */
static void *grow(void *ptr, uint32_t count, size_t elem)
{
	void *n = realloc(ptr, (count + 1) * elem);
	if (!n) {
		fprintf(stderr, "out of memory\n");
		exit(1);
	}
	memset((char *)n + count * elem, 0, elem);
	return n;
}

typedef struct {
	const char *k[24];
	const char *v[24];
	int n;
	int used[24];
} kvlist;

/* split "k=v k=v" (in place); returns -1 on a word without '=' */
static int kv_split(char *s, kvlist *kv)
{
	kv->n = 0;
	for (char *t = strtok(s, " \t"); t; t = strtok(NULL, " \t")) {
		char *eq = strchr(t, '=');
		if (!eq || kv->n == 24)
			return -1;
		*eq = 0;
		kv->k[kv->n] = t;
		kv->v[kv->n] = eq + 1;
		kv->used[kv->n] = 0;
		kv->n++;
	}
	return 0;
}

static int kv_num(kvlist *kv, const char *key, uint64_t *out, int required)
{
	for (int i = 0; i < kv->n; i++)
		if (strcmp(kv->k[i], key) == 0) {
			char *e;
			*out = strtoull(kv->v[i], &e, 0);
			kv->used[i] = 1;
			return (*e || !*kv->v[i]) ? -1 : 0;
		}
	*out = 0;
	return required ? -1 : 0;
}

static const char *kv_str(kvlist *kv, const char *key)
{
	for (int i = 0; i < kv->n; i++)
		if (strcmp(kv->k[i], key) == 0) {
			kv->used[i] = 1;
			return kv->v[i];
		}
	return NULL;
}

static const char *kv_leftover(const kvlist *kv)
{
	for (int i = 0; i < kv->n; i++)
		if (!kv->used[i])
			return kv->k[i];
	return NULL;
}

static int parse_hex_bytes(char *s, uint8_t **out, size_t *len)
{
	*len = 0;
	*out = malloc(strlen(s) / 2 + 1);
	for (char *t = strtok(s, " \t"); t; t = strtok(NULL, " \t")) {
		char *e;
		unsigned long v = strtoul(t, &e, 16);
		if (*e || v > 255)
			return -1;
		(*out)[(*len)++] = (uint8_t)v;
	}
	return 0;
}

static int lookup_name(const char *const *names, int n, const char *s, uint64_t *out)
{
	for (int i = 0; i < n; i++)
		if (strcmp(names[i], s) == 0) {
			*out = (uint64_t)i;
			return 0;
		}
	char *e;
	*out = strtoull(s, &e, 0);
	return (*e || !*s) ? -1 : 0;
}

/* remove a ';' comment that is not inside quotes, and trim */
static char *clean_line(char *s)
{
	int q = 0;
	for (char *p = s; *p; p++) {
		if (*p == '"')
			q = !q;
		if (*p == ';' && !q) {
			*p = 0;
			break;
		}
	}
	while (isspace((unsigned char)*s))
		s++;
	size_t l = strlen(s);
	while (l && isspace((unsigned char)s[l - 1]))
		s[--l] = 0;
	return s;
}

int gxp_from_text(const char *text, gxp_program *p, char *err, size_t errlen)
{
	enum { SEC_NONE, SEC_SECONDARY, SEC_PRIMARY } sec = SEC_NONE;
	int have_vary = 0, have_gap = 0, have_tail = 0, lineno = 0;
	uint32_t n_lit = 0, n_dep = 0, n_tbd = 0, n_con = 0, n_ub = 0, n_par = 0;
	char *copy = malloc(strlen(text) + 1);
	strcpy(copy, text);
	memset(p, 0, sizeof(*p));
	p->hdr[H_MAGIC] = 0x00505847; /* "GXP\0" */

#define FAIL(...) do { failf(err, errlen, lineno, __VA_ARGS__); free(copy); gxp_free(p); return -1; } while (0)

	char *next = copy;
	while (next) {
		char *line = next;
		char *nl = strchr(line, '\n');
		next = nl ? nl + 1 : NULL;
		if (nl)
			*nl = 0;
		lineno++;
		char *s = clean_line(line);
		if (!*s)
			continue;

		if (s[0] != '.' || strncmp(s, ".inst", 5) == 0) {
			uint64_t w;
			char e2[200];
			if (sec == SEC_NONE)
				FAIL("instruction before .secondary or .primary");
			if (usse_asm(s, &w, e2, sizeof(e2)))
				FAIL("%s", e2);
			if (sec == SEC_PRIMARY) {
				p->primary = grow(p->primary, p->primary_count, 8);
				p->primary[p->primary_count++] = w;
			} else {
				p->secondary = grow(p->secondary, p->secondary_count, 8);
				p->secondary[p->secondary_count++] = w;
			}
			continue;
		}

		char *dir = s + 1, *rest = s + 1;
		while (*rest && !isspace((unsigned char)*rest))
			rest++;
		if (*rest)
			*rest++ = 0;
		while (isspace((unsigned char)*rest))
			rest++;

		if (strcmp(dir, "secondary") == 0) { sec = SEC_SECONDARY; continue; }
		if (strcmp(dir, "primary") == 0) { sec = SEC_PRIMARY; continue; }

		int hf = -1;
		for (int i = 0; i < H_FIELD_COUNT; i++)
			if (strcmp(gxp_fields[i].name, dir) == 0)
				hf = i;
		if (hf >= 0) {
			if (gxp_fields[hf].role == GXP_DERIVED || hf == H_MAGIC)
				FAIL(".%s is computed from the layout and cannot be set", dir);
			char *e;
			unsigned long long v = strtoull(rest, &e, 0);
			unsigned bits = gxp_fields[hf].size * 8;
			if (*e || !*rest || (bits < 64 && v >> bits))
				FAIL(".%s needs a number that fits in %u bytes", dir, gxp_fields[hf].size);
			p->hdr[hf] = (uint32_t)v;
			continue;
		}

		if (strcmp(dir, "vertex_varyings") == 0 || strcmp(dir, "fragment_varyings") == 0) {
			int frag = dir[0] == 'f';
			const vfield *vf = frag ? frag_fields : vtx_fields;
			int nvf = frag ? NV(frag_fields) : NV(vtx_fields);
			kvlist kv;
			if (have_vary)
				FAIL("varyings given twice");
			if (kv_split(rest, &kv))
				FAIL("expected name=value pairs");
			p->is_fragment = frag;
			p->varyings_fixed_len = frag ? 20 : 32;
			if (!frag) {
				uint64_t vs;
				if (kv_num(&kv, "size", &vs, 0))
					FAIL("bad value for size");
				if (vs == 0)
					vs = 32;
				if (vs != 28 && vs != 32)
					FAIL("vertex varyings size is 28 or 32");
				p->varyings_fixed_len = (size_t)vs;
			}
			for (int i = 0; i < nvf; i++) {
				uint64_t v;
				if (vf[i].derived)
					continue;
				if (kv_num(&kv, vf[i].name, &v, 0))
					FAIL("bad value for %s", vf[i].name);
				if (vf[i].size < 8 && v >> (8 * vf[i].size))
					FAIL("%s does not fit in %u bytes", vf[i].name, vf[i].size);
				wrn(p->varyings_fixed + vf[i].off, vf[i].size, v);
			}
			if (frag)
				wrn(p->varyings_fixed + 16, 4, 4);
			else if (p->varyings_fixed_len == 28 && rdn(p->varyings_fixed + 28, 4))
				FAIL("size=28 leaves no room for the semantic offsets; they must be 0");
			if (kv_leftover(&kv))
				FAIL("unknown varyings field '%s'", kv_leftover(&kv));
			have_vary = 1;
			continue;
		}

		if (strcmp(dir, "input") == 0) {
			kvlist kv;
			uint64_t a, b, c, d;
			if (kv_split(rest, &kv) || kv_num(&kv, "input_word", &a, 1) || kv_num(&kv, "texture_index", &b, 1) ||
			    kv_num(&kv, "iterator_bits", &c, 1) || kv_num(&kv, "sampler_bits", &d, 1) || kv_leftover(&kv))
				FAIL(".input needs input_word=, texture_index=, iterator_bits=, sampler_bits=");
			p->frag_inputs = grow(p->frag_inputs, p->frag_input_count, sizeof(gxp_frag_input));
			gxp_frag_input *in = &p->frag_inputs[p->frag_input_count++];
			in->input_word = (uint32_t)a;
			in->texture_index = (uint32_t)b;
			in->iterator_bits = (uint32_t)c;
			in->sampler_bits = (uint32_t)d;
			continue;
		}

		if (strcmp(dir, "literal") == 0) {
			kvlist kv;
			uint64_t a, b;
			if (kv_split(rest, &kv) || kv_num(&kv, "offset", &a, 1) || kv_num(&kv, "data", &b, 1) || kv_leftover(&kv))
				FAIL(".literal needs offset= and data=");
			p->literals = grow(p->literals, n_lit, sizeof(gxp_literal));
			p->literals[n_lit].offset = (uint32_t)a;
			p->literals[n_lit++].data = (uint32_t)b;
			continue;
		}

		if (strcmp(dir, "dep_sampler") == 0 || strcmp(dir, "tb_dep_sampler") == 0) {
			kvlist kv;
			uint64_t a, b;
			int tb = dir[0] == 't';
			if (kv_split(rest, &kv) || kv_num(&kv, "layout_offset", &a, 1) || kv_num(&kv, "sa_offset", &b, 1) ||
			    kv_leftover(&kv))
				FAIL(".%s needs layout_offset= and sa_offset=", dir);
			gxp_dep_sampler **arr = tb ? &p->tb_dep_samplers : &p->dep_samplers;
			uint32_t *cnt = tb ? &n_tbd : &n_dep;
			*arr = grow(*arr, *cnt, sizeof(gxp_dep_sampler));
			(*arr)[*cnt].resource_index_layout_offset = (uint16_t)a;
			(*arr)[(*cnt)++].sa_offset = (uint16_t)b;
			continue;
		}

		if (strcmp(dir, "container") == 0) {
			kvlist kv;
			uint64_t a, b, c, d;
			if (kv_split(rest, &kv) || kv_num(&kv, "index", &a, 1) || kv_num(&kv, "src_offset", &b, 0) ||
			    kv_num(&kv, "base_sa_offset", &c, 1) || kv_num(&kv, "size_in_f32", &d, 1) || kv_leftover(&kv))
				FAIL(".container needs index=, base_sa_offset=, size_in_f32= (src_offset= optional)");
			p->containers = grow(p->containers, n_con, sizeof(gxp_container));
			gxp_container *ct = &p->containers[n_con++];
			ct->index = (uint16_t)a;
			ct->src_offset = (uint16_t)b;
			ct->base_sa_offset = (uint16_t)c;
			ct->size_in_f32 = (uint16_t)d;
			continue;
		}

		if (strcmp(dir, "uniform_buffer") == 0) {
			kvlist kv;
			uint64_t a, b, c;
			if (kv_split(rest, &kv) || kv_num(&kv, "reside_buffer", &a, 1) || kv_num(&kv, "ldst_base_offset", &b, 1) ||
			    kv_num(&kv, "ldst_base_value", &c, 1) || kv_leftover(&kv))
				FAIL(".uniform_buffer needs reside_buffer=, ldst_base_offset=, ldst_base_value=");
			p->uniform_buffers = grow(p->uniform_buffers, n_ub, sizeof(gxp_uniform_buffer));
			gxp_uniform_buffer *u = &p->uniform_buffers[n_ub++];
			u->reside_buffer = (uint16_t)a;
			u->ldst_base_offset = (uint16_t)b;
			u->ldst_base_value = (uint32_t)c;
			continue;
		}

		if (strcmp(dir, "param") == 0) {
			kvlist kv;
			uint64_t cat, type, comps, cont, sem, semi, arr, res;
			if (rest[0] != '"' || !strchr(rest + 1, '"'))
				FAIL(".param needs a quoted name first");
			char *endq = strchr(rest + 1, '"');
			*endq = 0;
			char *name = rest + 1;
			const char *cs, *ts;
			if (kv_split(endq + 1, &kv))
				FAIL("expected name=value pairs after the parameter name");
			cs = kv_str(&kv, "category");
			ts = kv_str(&kv, "type");
			if (!cs || lookup_name(cat_names, NV(cat_names), cs, &cat) || cat > 15)
				FAIL("bad or missing category=");
			if (!ts || lookup_name(type_names, NV(type_names), ts, &type) || type > 15)
				FAIL("bad or missing type=");
			if (kv_num(&kv, "components", &comps, 1) || comps > 15 || kv_num(&kv, "container", &cont, 1) || cont > 15 ||
			    kv_num(&kv, "semantic", &sem, 0) || sem > 255 || kv_num(&kv, "semantic_index", &semi, 0) || semi > 255 ||
			    kv_num(&kv, "array_size", &arr, 1) || kv_num(&kv, "resource_index", &res, 1) || kv_leftover(&kv))
				FAIL(".param needs components=, container=, array_size=, resource_index= (semantic= optional)");
			p->params = grow(p->params, n_par, sizeof(gxp_param));
			gxp_param *q = &p->params[n_par++];
			q->name = malloc(strlen(name) + 1);
			strcpy(q->name, name);
			q->category = (uint8_t)cat;
			q->type = (uint8_t)type;
			q->component_count = (uint8_t)comps;
			q->container_index = (uint8_t)cont;
			q->semantic = (uint8_t)sem;
			q->semantic_index = (uint8_t)semi;
			q->array_size = (uint32_t)arr;
			q->resource_index = (uint32_t)res;
			p->hdr[H_PARAMETER_COUNT] = n_par; /* so gxp_free sees the names */
			continue;
		}

		if (strcmp(dir, "header_extra") == 0 || strcmp(dir, "code_gap") == 0 || strcmp(dir, "tail") == 0 ||
		    strcmp(dir, "texture_query") == 0) {
			uint8_t *b;
			size_t l;
			if (parse_hex_bytes(rest, &b, &l)) {
				free(b);
				FAIL(".%s takes hex bytes", dir);
			}
			if (dir[0] == 'h') { free(p->header_extra); p->header_extra = b; p->header_extra_len = l; }
			else if (dir[0] == 'c') { free(p->code_gap); p->code_gap = b; p->code_gap_len = l; have_gap = 1; }
			else if (dir[1] == 'e') { free(p->texture_query); p->texture_query = b; p->texture_query_len = l; }
			else { free(p->tail); p->tail = b; p->tail_len = l; have_tail = 1; }
			continue;
		}

		FAIL("unknown directive .%s", dir);
	}
	lineno = 0;

	if (!have_vary)
		FAIL("missing .vertex_varyings or .fragment_varyings");
	if ((p->hdr[H_PROGRAM_FLAGS] & 1) != (uint32_t)p->is_fragment)
		FAIL("program_flags bit 0 says %s, but the varyings block is for a %s program",
		     (p->hdr[H_PROGRAM_FLAGS] & 1) ? "fragment" : "vertex", p->is_fragment ? "fragment" : "vertex");
	if (!p->is_fragment && p->frag_input_count)
		FAIL(".input is only for fragment programs");

	p->hdr[H_LITERAL_COUNT] = n_lit;
	p->hdr[H_DEP_SAMPLER_COUNT] = n_dep;
	p->hdr[H_TB_DEP_SAMPLER_COUNT] = n_tbd;
	p->hdr[H_CONTAINER_COUNT] = n_con;
	p->hdr[H_UNIFORM_BUFFER_COUNT] = n_ub;
	p->hdr[H_PARAMETER_COUNT] = n_par;
	/* writer and gxp_free expect allocated arrays */
	if (!p->literals) p->literals = grow(NULL, 0, sizeof(gxp_literal));
	if (!p->dep_samplers) p->dep_samplers = grow(NULL, 0, sizeof(gxp_dep_sampler));
	if (!p->tb_dep_samplers) p->tb_dep_samplers = grow(NULL, 0, sizeof(gxp_dep_sampler));
	if (!p->containers) p->containers = grow(NULL, 0, sizeof(gxp_container));
	if (!p->uniform_buffers) p->uniform_buffers = grow(NULL, 0, sizeof(gxp_uniform_buffer));
	if (!p->params) p->params = grow(NULL, 0, sizeof(gxp_param));
	if (!p->primary) p->primary = grow(NULL, 0, 8);
	if (!p->secondary) p->secondary = grow(NULL, 0, 8);
	if (!p->frag_inputs) p->frag_inputs = grow(NULL, 0, sizeof(gxp_frag_input));

	if (!have_gap) {
		p->code_gap_len = default_gap(p);
		p->code_gap = calloc(p->code_gap_len + 1, 1);
	}
	if (!have_tail) {
		uint64_t v_end = varyings_end(p), n = p->secondary_count;
		(void)v_end; (void)n;
		uint64_t size = p->texture_query_len + gxp_primary_offset(p) + 8ull * p->primary_count + 8ull * n_lit + 4ull * n_dep +
		                4ull * n_tbd + 8ull * n_con + 8ull * n_ub + 16ull * n_par;
		for (uint32_t i = 0; i < n_par; i++)
			size += strlen(p->params[i].name) + 1;
		p->tail_len = (size_t)((4 - size % 4) % 4);
		p->tail = calloc(p->tail_len + 1, 1);
	}
#undef FAIL
	free(copy);
	return 0;
}
