/*
 * gxptool - inspect, disassemble and assemble PS Vita GXP shader programs.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 *   gxptool dump FILE.gxp            readable layout listing
 *   gxptool roundtrip FILE.gxp...    parse, lay out again, compare bytes
 *   gxptool rewrite IN.gxp OUT.gxp   parse, lay out again, save
 *   gxptool disasm FILE.gxp          program as assembler text (stdout)
 *   gxptool asm [--allow-sched-hazard] IN.txt OUT.gxp
 *                                    assemble text into a GXP file; refuses
 *                                    the run 6 scheduling hazard
 *   gxptool textcheck FILE.gxp...    disassemble, assemble, compare bytes
 *   gxptool forms                    instruction forms and their bit fields
 *   gxptool expand SHORT.gxs         short form as full-form text (stdout)
 *   gxptool shortcheck SHORT.gxs REF.gxp...
 *                                    assemble short forms, compare with
 *                                    reference files (bytes, then fields)
 *   gxptool eval [--allow-hazards] FILE.gxp...
 *                                    run fragment shaders on the PC (host
 *                                    evaluator, eval.h); report refusals,
 *                                    hazards and warnings
 *   gxptool evalcmp A.gxp B.gxp [N]  run both on N random inputs (default
 *                                    1000) and compare the outputs
 *                                    (eval and evalcmp also take short form)
 *
 * asm takes full-form text or short-form text (a file whose first
 * directive is .shader); see shortform.h.
 */
#include "eval.h"
#include "gxp.h"
#include "gxptext.h"
#include "shortform.h"
#include "usse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *load(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		perror(path);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *b = malloc(n > 0 ? (size_t)n + 1 : 1);
	if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
		fprintf(stderr, "%s: read failed\n", path);
		fclose(f);
		free(b);
		return NULL;
	}
	fclose(f);
	b[n] = 0; /* so text files can be used as strings */
	*len = (size_t)n;
	return b;
}

/* Shader sources saved on Windows end their lines with CR LF: drop the CR
 * of each pair so the text reads the same as with LF alone. */
static void strip_cr(char *s, size_t *len)
{
	char *d = s;
	for (const char *r = s; *r; r++)
		if (!(r[0] == '\r' && r[1] == '\n'))
			*d++ = *r;
	*d = 0;
	if (len)
		*len = (size_t)(d - s);
}

static char *load_text(const char *path, size_t *len)
{
	char *t = (char *)load(path, len);
	if (t)
		strip_cr(t, len);
	return t;
}

static int save(const char *path, const uint8_t *b, size_t n)
{
	FILE *f = fopen(path, "wb");
	int rc = !f || fwrite(b, 1, n, f) != n;
	if (f && fclose(f))
		rc = 1;
	if (rc)
		perror(path);
	return rc;
}

static const char *base_name(const char *path)
{
	const char *s = strrchr(path, '/'), *b = strrchr(path, '\\');
	if (b > s)
		s = b;
	return s ? s + 1 : path;
}

/* report the first byte that differs */
static int compare(const char *path, const uint8_t *a, size_t al, const uint8_t *b, size_t bl, const char *what)
{
	if (al == bl && memcmp(a, b, al) == 0)
		return 0;
	size_t i = 0;
	while (i < al && i < bl && a[i] == b[i])
		i++;
	printf("FAIL  %s: %s: first difference at 0x%zx (in %zu bytes, out %zu bytes)\n", path, what, i, al, bl);
	return 1;
}

static int roundtrip(const char *path)
{
	size_t len, outlen;
	uint8_t *buf = load(path, &len), *out;
	char err[256];
	gxp_program p;
	if (!buf)
		return 1;
	if (gxp_parse(&p, buf, len, err, sizeof(err))) {
		printf("FAIL  %s: parse: %s\n", path, err);
		free(buf);
		return 1;
	}
	if (gxp_write(&p, &out, &outlen, err, sizeof(err))) {
		printf("FAIL  %s: write: %s\n", path, err);
		gxp_free(&p);
		free(buf);
		return 1;
	}
	int bad = compare(path, buf, len, out, outlen, "layout");
	if (!bad)
		printf("OK    %s (%zu bytes)\n", path, len);
	free(out);
	gxp_free(&p);
	free(buf);
	return bad;
}

static int dump(const char *path)
{
	size_t len;
	uint8_t *buf = load(path, &len);
	char err[256];
	gxp_program p;
	if (!buf)
		return 1;
	if (gxp_parse(&p, buf, len, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", path, err);
		free(buf);
		return 1;
	}
	printf("== %s\n", path);
	gxp_dump(&p, buf, len, stdout);
	gxp_free(&p);
	free(buf);
	return 0;
}

static int rewrite(const char *in, const char *outpath)
{
	size_t len, outlen;
	uint8_t *buf = load(in, &len), *out;
	char err[256];
	gxp_program p;
	if (!buf)
		return 1;
	if (gxp_parse(&p, buf, len, err, sizeof(err)) || gxp_write(&p, &out, &outlen, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", in, err);
		free(buf);
		return 1;
	}
	int rc = save(outpath, out, outlen);
	free(out);
	gxp_free(&p);
	free(buf);
	return rc;
}

static int disasm(const char *path)
{
	size_t len;
	uint8_t *buf = load(path, &len);
	char err[256];
	gxp_program p;
	if (!buf)
		return 1;
	if (gxp_parse(&p, buf, len, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", path, err);
		free(buf);
		return 1;
	}
	gxp_to_text(&p, stdout, base_name(path));
	gxp_free(&p);
	free(buf);
	return 0;
}

static int allow_sched_hazard;

/* refuse the run 6 scheduling hazard in anything assembled by hand */
static int sched_ok(const char *in, const uint8_t *bin, size_t len)
{
	gxp_program p;
	char err[600];
	if (gxp_parse(&p, bin, len, err, sizeof(err)))
		return 1;
	if (p.hdr[H_PRIMARY_PHASE_COUNT] >= 2) {
		/* every phase entry must be a phas instruction: hardware run 21's
		 * probe 24 started phase 2 one instruction early and crashed the
		 * GPU. Never waived. */
		uint32_t phases = p.hdr[H_PRIMARY_PHASE_COUNT];
		for (uint32_t k = 1; k < phases; k++) {
			const uint8_t *t = p.code_gap + p.code_gap_len - 4 * (phases - k);
			uint32_t at = t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24;
			char line[256] = "";
			if (at < p.primary_count)
				usse_disasm(p.primary[at], line, sizeof(line));
			if (p.code_gap_len < 4 * phases || strncmp(line + strspn(line, " \t"), "phas", 4)) {
				fprintf(stderr, "%s: the phase entry table starts phase %u at instruction %u, which is not a phas "
				                "(%s); a wrong entry crashed the GPU in hardware run 21\n",
				        in, k + 1, (unsigned)at, at < p.primary_count ? line : "past the end");
				gxp_free(&p);
				return 0;
			}
		}
	}
	int ok = allow_sched_hazard || usse_sched_check(p.primary, p.primary_count, err, sizeof(err)) == 0;
	if (!ok)
		fprintf(stderr, "%s: %s (gxptool asm --allow-sched-hazard builds it anyway)\n", in, err);
	gxp_free(&p);
	return ok;
}

static int assemble(const char *in, const char *outpath)
{
	size_t len, outlen;
	char *text = load_text(in, &len);
	uint8_t *out;
	char err[256];
	gxp_program p;
	if (!text)
		return 1;
	if (gxs_is_short(text)) {
		if (gxs_assemble(text, &out, &outlen, err, sizeof(err))) {
			fprintf(stderr, "%s: %s\n", in, err);
			free(text);
			return 1;
		}
		free(text);
		int rc = sched_ok(in, out, outlen) ? save(outpath, out, outlen) : 1;
		free(out);
		return rc;
	}
	if (gxp_from_text(text, &p, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", in, err);
		free(text);
		return 1;
	}
	free(text);
	if (gxp_write(&p, &out, &outlen, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", in, err);
		gxp_free(&p);
		return 1;
	}
	int rc = sched_ok(in, out, outlen) ? save(outpath, out, outlen) : 1;
	free(out);
	gxp_free(&p);
	return rc;
}

/* file -> text -> program -> bytes, compared with the file */
static int textcheck(const char *path)
{
	size_t len, outlen;
	uint8_t *buf = load(path, &len), *out = NULL;
	char err[256];
	gxp_program p, q;
	if (!buf)
		return 1;
	if (gxp_parse(&p, buf, len, err, sizeof(err))) {
		printf("FAIL  %s: parse: %s\n", path, err);
		free(buf);
		return 1;
	}
	FILE *t = tmpfile();
	if (!t) {
		perror("tmpfile");
		gxp_free(&p);
		free(buf);
		return 1;
	}
	int raw = gxp_to_text(&p, t, base_name(path));
	uint32_t ninst = p.primary_count + p.secondary_count;
	gxp_free(&p);
	long tl = ftell(t);
	char *text = malloc((size_t)tl + 1);
	rewind(t);
	size_t got = fread(text, 1, (size_t)tl, t);
	text[got] = 0;
	fclose(t);

	int bad = 1;
	if (gxp_from_text(text, &q, err, sizeof(err))) {
		printf("FAIL  %s: assemble: %s\n", path, err);
	} else if (gxp_write(&q, &out, &outlen, err, sizeof(err))) {
		printf("FAIL  %s: write: %s\n", path, err);
		gxp_free(&q);
	} else {
		bad = compare(path, buf, len, out, outlen, "text round trip");
		if (!bad)
			printf("OK    %s (%zu bytes, %u instructions, %d raw)\n", path, len, ninst, raw);
		gxp_free(&q);
	}
	free(out);
	free(text);
	free(buf);
	return bad;
}

static int expand(const char *in)
{
	size_t len;
	char *text = load_text(in, &len), *full, err[300];
	if (!text)
		return 1;
	if (!gxs_is_short(text)) {
		fprintf(stderr, "%s: not short form (first directive is not .shader)\n", in);
		free(text);
		return 1;
	}
	if (gxs_expand(text, &full, err, sizeof(err))) {
		fprintf(stderr, "%s: %s\n", in, err);
		free(text);
		return 1;
	}
	fputs(full, stdout);
	free(full);
	free(text);
	return 0;
}

/* list every reflection difference between two parsed programs */
static int field_diff(const gxp_program *a, const gxp_program *b)
{
	int n = 0;
	for (int i = 0; i < H_FIELD_COUNT; i++) {
		if (gxp_fields[i].role == GXP_DERIVED || a->hdr[i] == b->hdr[i])
			continue;
		printf("      header %-28s short 0x%x, reference 0x%x\n", gxp_fields[i].name, a->hdr[i], b->hdr[i]);
		n++;
	}
	if (a->varyings_fixed_len != b->varyings_fixed_len || memcmp(a->varyings_fixed, b->varyings_fixed, a->varyings_fixed_len < b->varyings_fixed_len ? a->varyings_fixed_len : b->varyings_fixed_len)) {
		printf("      varyings block differs\n");
		n++;
	}
	if (a->frag_input_count != b->frag_input_count) {
		printf("      input count %u vs %u\n", a->frag_input_count, b->frag_input_count);
		n++;
	} else
		for (uint32_t i = 0; i < a->frag_input_count; i++)
			if (memcmp(&a->frag_inputs[i], &b->frag_inputs[i], sizeof(gxp_frag_input))) {
				printf("      input %u: short 0x%08x/0x%x/0x%x, reference 0x%08x/0x%x/0x%x\n", i,
				       a->frag_inputs[i].input_word, a->frag_inputs[i].iterator_bits, a->frag_inputs[i].sampler_bits,
				       b->frag_inputs[i].input_word, b->frag_inputs[i].iterator_bits, b->frag_inputs[i].sampler_bits);
				n++;
			}
	if (a->hdr[H_PARAMETER_COUNT] != b->hdr[H_PARAMETER_COUNT]) {
		printf("      parameter count %u vs %u\n", a->hdr[H_PARAMETER_COUNT], b->hdr[H_PARAMETER_COUNT]);
		n++;
	} else
		for (uint32_t i = 0; i < a->hdr[H_PARAMETER_COUNT]; i++) {
			const gxp_param *x = &a->params[i], *y = &b->params[i];
			if (strcmp(x->name, y->name) || x->category != y->category || x->type != y->type ||
			    x->component_count != y->component_count || x->container_index != y->container_index ||
			    x->semantic != y->semantic || x->semantic_index != y->semantic_index ||
			    x->array_size != y->array_size || x->resource_index != y->resource_index) {
				printf("      parameter %u (%s) differs\n", i, y->name);
				n++;
			}
		}
	if (a->hdr[H_CONTAINER_COUNT] != b->hdr[H_CONTAINER_COUNT] ||
	    memcmp(a->containers, b->containers, a->hdr[H_CONTAINER_COUNT] * sizeof(gxp_container))) {
		printf("      containers differ\n");
		n++;
	}
	if (a->hdr[H_LITERAL_COUNT] != b->hdr[H_LITERAL_COUNT]) {
		printf("      literal count %u vs %u\n", a->hdr[H_LITERAL_COUNT], b->hdr[H_LITERAL_COUNT]);
		n++;
	} else if (memcmp(a->literals, b->literals, a->hdr[H_LITERAL_COUNT] * sizeof(gxp_literal))) {
		printf("      literal table differs (same count)\n");
		n++;
	}
	if (a->hdr[H_DEP_SAMPLER_COUNT] == b->hdr[H_DEP_SAMPLER_COUNT] &&
	    memcmp(a->dep_samplers, b->dep_samplers, a->hdr[H_DEP_SAMPLER_COUNT] * sizeof(gxp_dep_sampler))) {
		printf("      dependent sampler table differs\n");
		n++;
	}
	if (a->texture_query_len != b->texture_query_len ||
	    (a->texture_query_len && memcmp(a->texture_query, b->texture_query, a->texture_query_len))) {
		printf("      texture query block differs\n");
		n++;
	}
	if (a->primary_count != b->primary_count || memcmp(a->primary, b->primary, 8 * a->primary_count) ||
	    a->secondary_count != b->secondary_count || memcmp(a->secondary, b->secondary, 8 * a->secondary_count)) {
		printf("      code differs\n");
		n++;
	}
	return n;
}

/* Assemble a short-form file and compare it with a reference .gxp: bytes
 * first; if they differ, field by field (GUIDs listed apart, since ours
 * are our own hashes). Returns 0 when the only differences are GUIDs. */
static int shortcheck_one(const char *src, const char *ref)
{
	size_t sl, rl, ol;
	char *text = load_text(src, &sl), err[300];
	uint8_t *rb = load(ref, &rl), *out;
	if (!text || !rb) {
		free(text);
		free(rb);
		return 1;
	}
	if (gxs_assemble(text, &out, &ol, err, sizeof(err))) {
		printf("FAIL  %s: %s\n", src, err);
		free(text);
		free(rb);
		return 1;
	}
	free(text);
	int bad = 1;
	if (ol == rl && memcmp(out, rb, rl) == 0) {
		printf("OK    %s = %s byte for byte\n", base_name(src), base_name(ref));
		bad = 0;
	} else {
		gxp_program a, b;
		if (gxp_parse(&a, out, ol, err, sizeof(err)) || gxp_parse(&b, rb, rl, err, sizeof(err))) {
			printf("FAIL  %s: parse: %s\n", src, err);
		} else {
			/* compare with the reference's GUIDs so only real differences show */
			uint32_t g0 = a.hdr[H_BINARY_GUID], g1 = a.hdr[H_SOURCE_GUID];
			a.hdr[H_BINARY_GUID] = b.hdr[H_BINARY_GUID];
			a.hdr[H_SOURCE_GUID] = b.hdr[H_SOURCE_GUID];
			uint8_t *o2;
			size_t l2;
			int same_but_guid = !gxp_write(&a, &o2, &l2, err, sizeof(err)) && l2 == rl && memcmp(o2, rb, rl) == 0;
			if (same_but_guid)
				free(o2);
			if (same_but_guid) {
				printf("OK    %s = %s except the GUIDs (ours 0x%08x/0x%08x)\n", base_name(src), base_name(ref), g0, g1);
				bad = 0;
			} else {
				printf("DIFF  %s vs %s (%zu vs %zu bytes):\n", base_name(src), base_name(ref), ol, rl);
				if (!field_diff(&a, &b))
					printf("      (no field differs; layout bytes do)\n");
			}
			gxp_free(&a);
			gxp_free(&b);
		}
	}
	free(out);
	free(rb);
	return bad;
}

static int shortcheck(int argc, char **argv)
{
	int fails = 0, n = 0;
	if ((argc - 2) % 2) {
		fprintf(stderr, "shortcheck takes pairs: SHORT.gxs REF.gxp ...\n");
		return 2;
	}
	for (int i = 2; i + 1 < argc; i += 2, n++)
		fails += shortcheck_one(argv[i], argv[i + 1]) != 0;
	printf("%d of %d matched (byte for byte, or all but the GUIDs)\n", n - fails, n);
	return fails != 0;
}

static void usage(void)
{
	fprintf(stderr,
	        "usage: gxptool dump FILE.gxp\n"
	        "       gxptool roundtrip FILE.gxp...\n"
	        "       gxptool rewrite IN.gxp OUT.gxp\n"
	        "       gxptool disasm FILE.gxp\n"
	        "       gxptool asm [--allow-sched-hazard] IN.txt OUT.gxp\n"
	        "       gxptool textcheck FILE.gxp...\n"
	        "       gxptool forms\n"
	        "       gxptool expand SHORT.gxs\n"
	        "       gxptool shortcheck SHORT.gxs REF.gxp [SHORT.gxs REF.gxp ...]\n"
	        "       gxptool eval [--allow-hazards] FILE.gxp...\n"
	        "       gxptool evalcmp A.gxp B.gxp [SEEDS]\n");
}

static int ev_flags;

static ev_prog *ev_open(const char *path, char *err, size_t errlen)
{
	size_t len;
	uint8_t *buf = load(path, &len);
	gxp_program p;
	ev_prog *e = NULL;
	if (!buf) {
		snprintf(err, errlen, "can't read the file");
		return NULL;
	}
	if (gxs_is_short((const char *)buf)) { /* short form: assemble it first */
		uint8_t *bin;
		strip_cr((char *)buf, &len);
		if (gxs_assemble((const char *)buf, &bin, &len, err, errlen)) {
			free(buf);
			return NULL;
		}
		free(buf);
		buf = bin;
	}
	if (gxp_parse(&p, buf, len, err, errlen) == 0) {
		e = ev_load(&p, base_name(path), ev_flags, err, errlen);
		gxp_free(&p);
	}
	free(buf);
	return e;
}

static int eval_one(const char *path)
{
	char err[1024];
	ev_out o;
	ev_prog *e = ev_open(path, err, sizeof(err));
	if (!e) {
		printf("REFUSED %s: %s\n", path, err);
		return 1;
	}
	if (ev_run(e, 1, &o, err, sizeof(err))) {
		printf("FAIL  %s: %s\n", path, err);
		ev_free(e);
		return 1;
	}
	char txt[1024];
	ev_format(&o, txt, sizeof(txt));
	printf("OK    %s: seed 1 gives %s%s, %d warning%s\n", path, txt, o.nout ? "" : o.f16 ? " f16" : " f32",
	       ev_warning_count(e), ev_warning_count(e) == 1 ? "" : "s");
	ev_warnings(e, stdout);
	ev_free(e);
	return 0;
}

static int evalcmp(const char *a, const char *b, int seeds)
{
	char err[1024];
	ev_prog *ea = ev_open(a, err, sizeof(err)), *eb = NULL;
	int bad = 0;
	float worst = 0.0f;
	if (!ea) {
		printf("REFUSED %s: %s\n", a, err);
		return 1;
	}
	if (!(eb = ev_open(b, err, sizeof(err)))) {
		printf("REFUSED %s: %s\n", b, err);
		ev_free(ea);
		return 1;
	}
	for (int s = 1; s <= seeds && bad < 5; s++) {
		ev_out x, y;
		if (ev_run(ea, (uint32_t)s, &x, err, sizeof(err)) || ev_run(eb, (uint32_t)s, &y, err, sizeof(err))) {
			printf("FAIL  seed %d: %s\n", s, err);
			bad = 5;
			break;
		}
		char why[200];
		if (!ev_same(&x, &y, EV_TOL, &worst, why, sizeof(why))) {
			char tx[1024], ty[1024];
			ev_format(&x, tx, sizeof(tx));
			ev_format(&y, ty, sizeof(ty));
			printf("DIFF  seed %d (%s): %s gives %s, %s gives %s\n", s, why, base_name(a), tx, base_name(b), ty);
			bad++;
		}
	}
	ev_warnings(ea, stdout);
	ev_warnings(eb, stdout);
	if (!bad)
		printf("SAME  %s and %s on %d inputs (largest difference %g)\n", a, b, seeds, worst);
	ev_free(ea);
	ev_free(eb);
	return bad != 0;
}

static int each(int argc, char **argv, int (*fn)(const char *), int summary)
{
	int fails = 0;
	for (int i = 2; i < argc; i++)
		fails += fn(argv[i]) != 0;
	if (summary)
		printf("%d of %d matched byte for byte\n", argc - 2 - fails, argc - 2);
	return fails != 0;
}

int main(int argc, char **argv)
{
	if (argc >= 3 && strcmp(argv[1], "dump") == 0)
		return each(argc, argv, dump, 0);
	if (argc >= 3 && strcmp(argv[1], "roundtrip") == 0)
		return each(argc, argv, roundtrip, 1);
	if (argc == 4 && strcmp(argv[1], "rewrite") == 0)
		return rewrite(argv[2], argv[3]);
	if (argc >= 3 && strcmp(argv[1], "disasm") == 0)
		return each(argc, argv, disasm, 0);
	if (argc == 4 && strcmp(argv[1], "asm") == 0)
		return assemble(argv[2], argv[3]);
	if (argc == 5 && strcmp(argv[1], "asm") == 0 && strcmp(argv[2], "--allow-sched-hazard") == 0) {
		allow_sched_hazard = 1;
		return assemble(argv[3], argv[4]);
	}
	if (argc >= 3 && strcmp(argv[1], "textcheck") == 0)
		return each(argc, argv, textcheck, 1);
	if (argc == 3 && strcmp(argv[1], "expand") == 0)
		return expand(argv[2]);
	if (argc >= 4 && strcmp(argv[1], "shortcheck") == 0)
		return shortcheck(argc, argv);
	if (argc >= 4 && strcmp(argv[1], "eval") == 0 && strcmp(argv[2], "--allow-hazards") == 0) {
		ev_flags = EV_ALLOW_HAZARDS;
		return each(argc - 1, argv + 1, eval_one, 0);
	}
	if (argc >= 3 && strcmp(argv[1], "eval") == 0)
		return each(argc, argv, eval_one, 0);
	if ((argc == 4 || argc == 5) && strcmp(argv[1], "evalcmp") == 0)
		return evalcmp(argv[2], argv[3], argc == 5 ? atoi(argv[4]) : 1000);
	if (argc == 2 && strcmp(argv[1], "forms") == 0) {
		usse_list_forms(stdout);
		return 0;
	}
	usage();
	return 2;
}
