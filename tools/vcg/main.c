/*
 * main.c - vcg command line.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 *   vcg [options] SHADER.cg
 *     -o OUT.gxs      write gxptool short form (default: stdout)
 *     -o OUT.gxp      write the finished shader (assembled with gxptool's code)
 *     --check REF.gxp assemble and compare with REF: every byte equal except
 *                     the two GUIDs (as gxptool shortcheck)
 *     -e NAME         entry function (default main, or the only function)
 *     -D NAME[=VAL]   define a macro;  -I DIR  include directory
 *     --gxs "LINE"    add a short-form header line (same as #pragma gxs LINE)
 *     --eval          run the compiled shader on gxptool's host evaluator and
 *                     the Cg source directly on the same random inputs, and
 *                     compare the outputs (milestone 2)
 *     --same REF.gxp  as --eval, and also run REF (Sony's shader) and compare
 *                     it with both
 *     --seeds N       how many random inputs (default 1000)
 * The short form is always assembled once as a check, so an operand the
 * hardware can't encode is caught here, not on the Vita.
 */
#include "vcg.h"
#include "../gxptool/eval.h"
#include "../gxptool/gxp.h"
#include "../gxptool/shortform.h"
#include "../gxptool/usse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static char *load(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "vcg: can't open %s\n", path);
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *b = malloc((size_t)n + 1);
	if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
		fclose(f);
		free(b);
		fprintf(stderr, "vcg: can't read %s\n", path);
		return NULL;
	}
	fclose(f);
	b[n] = 0;
	if (len)
		*len = (size_t)n;
	return b;
}

static int save(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	if (!f || fwrite(data, 1, len, f) != len) {
		fprintf(stderr, "vcg: can't write %s\n", path);
		if (f)
			fclose(f);
		return -1;
	}
	return fclose(f) ? -1 : 0;
}

static const char *base_name(const char *p)
{
	const char *s = strrchr(p, '/'), *b = strrchr(p, '\\');
	if (b && (!s || b > s))
		s = b;
	return s ? s + 1 : p;
}

static int ends_with(const char *s, const char *e)
{
	size_t a = strlen(s), b = strlen(e);
	return a >= b && strcmp(s + a - b, e) == 0;
}

static int check(const char *src, const uint8_t *out, size_t ol, const char *ref)
{
	size_t rl;
	char err[300];
	uint8_t *rb = (uint8_t *)load(ref, &rl);
	if (!rb)
		return 1;
	int bad = 1;
	if (ol == rl && memcmp(out, rb, rl) == 0) {
		printf("OK    %s = %s byte for byte\n", base_name(src), base_name(ref));
		bad = 0;
	} else {
		gxp_program a, b;
		if (gxp_parse(&a, out, ol, err, sizeof(err)) || gxp_parse(&b, rb, rl, err, sizeof(err))) {
			printf("FAIL  %s: parse: %s\n", src, err);
		} else {
			a.hdr[H_BINARY_GUID] = b.hdr[H_BINARY_GUID];
			a.hdr[H_SOURCE_GUID] = b.hdr[H_SOURCE_GUID];
			uint8_t *o2;
			size_t l2;
			if (!gxp_write(&a, &o2, &l2, err, sizeof(err))) {
				if (l2 == rl && memcmp(o2, rb, rl) == 0) {
					printf("OK    %s = %s except the GUIDs\n", base_name(src), base_name(ref));
					bad = 0;
				}
				free(o2);
			}
			if (bad)
				printf("DIFF  %s vs %s (%zu vs %zu bytes); compare 'gxptool disasm' of both\n", base_name(src),
				       base_name(ref), ol, rl);
			gxp_free(&a);
			gxp_free(&b);
		}
	}
	free(rb);
	return bad;
}

static ev_prog *ev_open(const uint8_t *b, size_t l, const char *label, char *err, size_t errlen)
{
	gxp_program p;
	if (gxp_parse(&p, b, l, err, errlen))
		return NULL;
	ev_prog *e = ev_load(&p, label, 0, err, errlen);
	gxp_free(&p);
	return e;
}

/* Milestone 2: equal behaviour. The compiled shader runs on gxptool's host
 * evaluator, the Cg source runs directly (ref.c), and Sony's shader (ref)
 * runs on the evaluator too, all on the same seeded inputs. */
static int behave(const char *src, const char *text, const vcg_ppopts *pp, const char *entry, const uint8_t *bin,
                  size_t bl, const char *ref, int seeds)
{
	char err[1024];
	ev_prog *ours = NULL, *sony = NULL;
	ev_out *cg = calloc((size_t)seeds, sizeof(*cg));
	int bad = 0, shown = 0;
	float worst_cg = 0.0f, worst_ref = 0.0f;
	if (!cg)
		return 1;
	if (!(ours = ev_open(bin, bl, base_name(src), err, sizeof(err)))) {
		printf("FAIL  %s: the host evaluator refuses vcg's output: %s\n", base_name(src), err);
		free(cg);
		return 1;
	}
	if (ref) {
		size_t rl;
		uint8_t *rb = (uint8_t *)load(ref, &rl);
		if (!rb || !(sony = ev_open(rb, rl, base_name(ref), err, sizeof(err)))) {
			if (rb)
				printf("FAIL  %s: the host evaluator refuses it: %s\n", base_name(ref), err);
			free(rb);
			ev_free(ours);
			free(cg);
			return 1;
		}
		free(rb);
	}
	if (vcg_reference(src, text, pp, entry, seeds, cg, err, sizeof(err))) {
		printf("FAIL  %s: the Cg reference: %s\n", base_name(src), err);
		bad = 1;
		seeds = 0;
	}
	for (int s = 0; s < seeds && shown < 5; s++) {
		ev_out o, r;
		char why[200], ta[1024], tb[1024];
		if (ev_run(ours, (uint32_t)(s + 1), &o, err, sizeof(err)) ||
		    (sony && ev_run(sony, (uint32_t)(s + 1), &r, err, sizeof(err)))) {
			printf("FAIL  %s: seed %d: %s\n", base_name(src), s + 1, err);
			bad = 1;
			break;
		}
		ev_out want = cg[s];
		if (!o.nout)
			for (int c = 0; c < 4; c++)
				want.v[c] = o.f16 ? ev_f16(want.v[c]) : want.v[c];
		if (!ev_same(&o, &want, EV_TOL, &worst_cg, why, sizeof(why))) {
			ev_format(&o, ta, sizeof(ta));
			ev_format(&want, tb, sizeof(tb));
			printf("DIFF  %s seed %d (%s): vcg's shader gives %s, the Cg source %s\n", base_name(src), s + 1, why, ta,
			       tb);
			bad = 1;
			shown++;
		}
		if (sony && !ev_same(&o, &r, EV_TOL, &worst_ref, why, sizeof(why))) {
			ev_format(&o, ta, sizeof(ta));
			ev_format(&r, tb, sizeof(tb));
			printf("DIFF  %s seed %d (%s): vcg's shader gives %s, %s %s\n", base_name(src), s + 1, why, ta,
			       base_name(ref), tb);
			bad = 1;
			shown++;
		}
	}
	if (ev_warning_count(ours)) {
		printf("FAIL  %s: vcg's shader does something the hardware reads differently:\n", base_name(src));
		ev_warnings(ours, stdout);
		bad = 1;
	}
	if (!bad && sony)
		printf("SAME  %s: vcg's shader = %s = the Cg source on %d inputs (largest difference %g and %g)\n",
		       base_name(src), base_name(ref), seeds, worst_ref, worst_cg);
	else if (!bad)
		printf("SAME  %s: vcg's shader = the Cg source on %d inputs (largest difference %g)\n", base_name(src),
		       seeds, worst_cg);
	ev_free(ours);
	ev_free(sony);
	free(cg);
	return bad;
}

static void usage(void)
{
	fprintf(stderr,
	        "usage: vcg [-o OUT.gxs|OUT.gxp] [--check REF.gxp] [-e ENTRY] [-D NAME[=V]] [-I DIR]\n"
	        "           [--gxs \"LINE\"] [--eval | --same REF.gxp] [--seeds N] SHADER.cg\n"
	        "Compiles a Cg-subset vertex or fragment shader for the PS Vita (see tools/vcg/README.md).\n");
}

int main(int argc, char **argv)
{
	vcg_ppopts pp;
	vcg_genopts go;
	const char *in = NULL, *outp = NULL, *ref = NULL, *same = NULL;
	int eval = 0, seeds = 1000;
	memset(&pp, 0, sizeof(pp));
	memset(&go, 0, sizeof(go));
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *v = i + 1 < argc ? argv[i + 1] : NULL;
		if (!strcmp(a, "-o") && v)
			outp = v, i++;
		else if (!strcmp(a, "--check") && v)
			ref = v, i++;
		else if (!strcmp(a, "--eval"))
			eval = 1;
		else if (!strcmp(a, "--same") && v)
			same = v, eval = 1, i++;
		else if (!strcmp(a, "--seeds") && v && atoi(v) > 0)
			seeds = atoi(v), i++;
		else if (!strcmp(a, "-e") && v)
			go.entry = v, i++;
		else if (!strcmp(a, "--gxs") && v && go.nextra < 16)
			go.extra[go.nextra++] = v, i++;
		else if (!strncmp(a, "-D", 2) && pp.ndefines < 32)
			pp.defines[pp.ndefines++] = a[2] ? a + 2 : (i++, v ? v : "");
		else if (!strncmp(a, "-I", 2) && pp.nincdirs < 16)
			pp.incdirs[pp.nincdirs++] = a[2] ? a + 2 : (i++, v ? v : ".");
		else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage();
			return 0;
		} else if (a[0] == '-' && a[1]) {
			fprintf(stderr, "vcg: unknown option %s\n", a);
			usage();
			return 2;
		} else if (!in)
			in = a;
		else {
			usage();
			return 2;
		}
	}
	if (!in) {
		usage();
		return 2;
	}
	char *text = load(in, NULL), *gxs = NULL, err[512];
	if (text)
		strip_cr(text, NULL);
	if (!text)
		return 1;
	go.source_name = base_name(in);
	if (vcg_compile(in, text, &pp, &go, &gxs, err, sizeof(err))) {
		fprintf(stderr, "%s\n", err);
		free(text);
		return 1;
	}

	uint8_t *bin = NULL;
	size_t bl = 0;
	char aerr[300];
	if (gxs_assemble(gxs, &bin, &bl, aerr, sizeof(aerr))) {
		fprintf(stderr, "%s: gxptool can't build the generated shader: %s\n", in, aerr);
		fprintf(stderr, "--- generated short form ---\n%s", gxs);
		free(gxs);
		free(text);
		return 1;
	}
	{
		gxp_program gp;
		char serr[600];
		if (!gxp_parse(&gp, bin, bl, serr, sizeof(serr))) {
			int bad = usse_sched_check(gp.primary, gp.primary_count, serr, sizeof(serr));
			gxp_free(&gp);
			if (bad) {
				fprintf(stderr, "%s: internal error, vcg's output breaks the scheduling rule: %s\n", in, serr);
				free(bin);
				free(gxs);
				free(text);
				return 1;
			}
		}
	}
	int rc = 0;
	if (outp && ends_with(outp, ".gxp"))
		rc = save(outp, bin, bl) ? 1 : 0;
	else if (outp)
		rc = save(outp, gxs, strlen(gxs)) ? 1 : 0;
	else if (!ref && !eval)
		fputs(gxs, stdout);
	if (!rc && ref)
		rc = check(in, bin, bl, ref);
	if (!rc && eval)
		rc = behave(in, text, &pp, go.entry, bin, bl, same, seeds);
	free(bin);
	free(gxs);
	free(text);
	return rc;
}
