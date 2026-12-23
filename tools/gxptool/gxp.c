/*
 * gxp.c - read, lay out again, and dump PS Vita GXP shader program files.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Layout rules this file assumes (all hold for vita2d's four shaders; any
 * file that breaks one is rejected with the rule's name, so new files tell
 * us what to learn next):
 *
 *   R1  Header is 0x98 bytes. Bytes from 0x98 to the varyings block are
 *       kept raw (GXP 1.5 files have one extra word there).
 *   R2  Varyings block follows the header. Vertex: 32 bytes, or 28 when the
 *       code starts at +28 (vita2d's 1.4 vertex shaders). Fragment: 20
 *       bytes, with a descriptor offset of 4 at byte 16, then 16 bytes per
 *       input descriptor.
 *   R3  Code starts right after the varyings block: the secondary program,
 *       then the phase entry table (header 0x4c, named from sgxl's GXP
 *       reader: one u32 per primary phase, the instruction where it starts),
 *       then the primary program. No alignment padding. Phase table bytes
 *       are kept raw (code_gap).
 *   R4  The secondary-end pointer is the phase table, and the secondary
 *       pointer is 8 * count before that.
 *   R5  Right after the primary program, in this order: literals, literal
 *       buffer data (only empty ones seen), dependent samplers, texture-buffer
 *       dependent samplers, containers, uniform buffers, parameters. Empty
 *       tables point at where they would start. Literals before the literal
 *       buffer data is confirmed by the test corpus; the order of the
 *       sampler tables is still a guess (always empty so far).
 *   R6  GXP 1.5: when the header word at 0x98 is nonzero it points at a
 *       texture query block right after the parameters (kept raw; 32 bytes
 *       in every sample so far). Name strings follow the parameters (or that
 *       block), NUL terminated, in parameter
 *       order. The size field is the end of the last string.
 *   R7  Bytes after size are padding, kept raw.
 */
#include "gxp.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define F(name, off, sz, st, role, note) { name, off, sz, st, role, note }

const gxp_field_info gxp_fields[H_FIELD_COUNT] = {
	[H_MAGIC]            = F("magic", 0x00, 4, GXP_KNOWN, GXP_KEEP, "\"GXP\\0\""),
	[H_MAJOR]            = F("major_version", 0x04, 1, GXP_KNOWN, GXP_KEEP, "1 in all samples"),
	[H_MINOR]            = F("minor_version", 0x05, 1, GXP_KNOWN, GXP_KEEP, "4 in all samples"),
	[H_SDK_VERSION]      = F("sdk_version", 0x06, 2, GXP_NAMED, GXP_KEEP, "0 in all samples"),
	[H_SIZE]             = F("size", 0x08, 4, GXP_KNOWN, GXP_DERIVED, "end of the name strings, padding not counted"),
	[H_BINARY_GUID]      = F("binary_guid", 0x0c, 4, GXP_UNKNOWN, GXP_KEEP, "likely a hash; how it is made and whether libgxm checks it is unknown (sgxl never reads it)"),
	[H_SOURCE_GUID]      = F("source_guid", 0x10, 4, GXP_UNKNOWN, GXP_KEEP, "likely a hash of the source; unknown"),
	[H_PROGRAM_FLAGS]    = F("program_flags", 0x14, 4, GXP_NAMED, GXP_KEEP, "bit 0 = fragment is confirmed; other bits see below"),
	[H_BUFFER_FLAGS]     = F("buffer_flags", 0x18, 4, GXP_NAMED, GXP_KEEP, "2 bits per buffer per Vita3K; 0x10000000 (buffer 14 = default uniforms, mode 1) whenever uniforms exist, 0 otherwise"),
	[H_TEXUNIT_FLAGS0]   = F("texunit_flags[0]", 0x1c, 4, GXP_NAMED, GXP_KEEP, "4 bits per texture unit per Vita3K; 1 on both texture fragment samples (non-dependent read fits)"),
	[H_TEXUNIT_FLAGS1]   = F("texunit_flags[1]", 0x20, 4, GXP_NAMED, GXP_KEEP, NULL),
	[H_PARAMETER_COUNT]  = F("parameter_count", 0x24, 4, GXP_KNOWN, GXP_DERIVED, NULL),
	[H_PARAMETERS_OFFSET]= F("parameters_offset", 0x28, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_VARYINGS_OFFSET]  = F("varyings_offset", 0x2c, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_PRIMARY_REG_COUNT]= F("primary_reg_count", 0x30, 2, GXP_NAMED, GXP_KEEP, "PA registers"),
	[H_SECONDARY_REG_COUNT]=F("secondary_reg_count", 0x32, 2, GXP_NAMED, GXP_KEEP, "SA registers"),
	[H_TEMP_REG_COUNT1]  = F("temp_reg_count1", 0x34, 4, GXP_NAMED, GXP_KEEP, NULL),
	[H_TEMP_REG_COUNT2]  = F("temp_reg_count2", 0x38, 2, GXP_NAMED, GXP_KEEP, "temps for programmable blending phase"),
	[H_PRIMARY_PHASE_COUNT]=F("primary_phase_count", 0x3a, 2, GXP_NAMED, GXP_KEEP, NULL),
	[H_PRIMARY_INSTR_COUNT]=F("primary_instr_count", 0x3c, 4, GXP_KNOWN, GXP_DERIVED, NULL),
	[H_PRIMARY_OFFSET]   = F("primary_offset", 0x40, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_SECONDARY_INSTR_COUNT]=F("secondary_instr_count", 0x44, 4, GXP_KNOWN, GXP_DERIVED, NULL),
	[H_SECONDARY_OFFSET] = F("secondary_offset", 0x48, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_PHASE_ENTRIES_OFFSET]=F("phase_entries_offset", 0x4c, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field; table of primary_phase_count u32 entry instruction indices (sgxl), 4 bytes before primary, value 0 in all samples"),
	[H_SCRATCH_BUFFER_COUNT]=F("scratch_buffer_count", 0x50, 4, GXP_NAMED, GXP_KEEP, NULL),
	[H_THREAD_BUFFER_COUNT]=F("thread_buffer_count", 0x54, 4, GXP_NAMED, GXP_KEEP, NULL),
	[H_LITERAL_BUFFER_COUNT]=F("literal_buffer_count", 0x58, 4, GXP_NAMED, GXP_KEEP, "0 in all samples; nonzero is rejected for now"),
	[H_DATA_BUFFER_COUNT]= F("data_buffer_count", 0x5c, 4, GXP_NAMED, GXP_KEEP, "2 in all samples; container 19 is also 2 f32 wide in all"),
	[H_TEXTURE_BUFFER_COUNT]=F("texture_buffer_count", 0x60, 4, GXP_NAMED, GXP_KEEP, NULL),
	[H_DEFAULT_UNIFORM_BUFFER_COUNT]=F("default_uniform_buffer_count", 0x64, 4, GXP_NAMED, GXP_KEEP, "in 32-bit words (sgxl: bytes = count * 4); matches container 14's size_in_f32 in samples"),
	[H_LITERAL_BUFFER_DATA_OFFSET]=F("literal_buffer_data_offset", 0x68, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_UNK_0X6C]         = F("unk_0x6c", 0x6c, 4, GXP_UNKNOWN, GXP_KEEP, "Vita3K: compiler_version; equals default_uniform_buffer_count in all samples; sgxl never reads it"),
	[H_LITERAL_COUNT]    = F("literal_count", 0x70, 4, GXP_KNOWN, GXP_DERIVED, NULL),
	[H_LITERAL_OFFSET]   = F("literal_offset", 0x74, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_UNIFORM_BUFFER_COUNT]=F("uniform_buffer_count", 0x78, 4, GXP_KNOWN, GXP_DERIVED, "sgxl: buffer refs (8 bytes each)"),
	[H_UNIFORM_BUFFER_OFFSET]=F("uniform_buffer_offset", 0x7c, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_DEP_SAMPLER_COUNT]= F("dependent_sampler_count", 0x80, 4, GXP_KNOWN, GXP_DERIVED, "sgxl: constant textures (4 bytes each)"),
	[H_DEP_SAMPLER_OFFSET]=F("dependent_sampler_offset", 0x84, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_TB_DEP_SAMPLER_COUNT]=F("tb_dependent_sampler_count", 0x88, 4, GXP_KNOWN, GXP_DERIVED, "sgxl: texture refs (4 bytes each)"),
	[H_TB_DEP_SAMPLER_OFFSET]=F("tb_dependent_sampler_offset", 0x8c, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
	[H_CONTAINER_COUNT]  = F("container_count", 0x90, 4, GXP_KNOWN, GXP_DERIVED, "sgxl: secondary DMA entries"),
	[H_CONTAINER_OFFSET] = F("container_offset", 0x94, 4, GXP_KNOWN, GXP_DERIVED, "relative to this field"),
};

/* ---- little-endian helpers ---- */

static uint32_t rd(const uint8_t *b, uint32_t size)
{
	uint32_t v = 0;
	for (uint32_t i = 0; i < size; i++)
		v |= (uint32_t)b[i] << (8 * i);
	return v;
}

static void wr(uint8_t *b, uint32_t size, uint32_t v)
{
	for (uint32_t i = 0; i < size; i++)
		b[i] = (uint8_t)(v >> (8 * i));
}

static uint64_t rd64(const uint8_t *b) { return (uint64_t)rd(b, 4) | ((uint64_t)rd(b + 4, 4) << 32); }
static void wr64(uint8_t *b, uint64_t v) { wr(b, 4, (uint32_t)v); wr(b + 4, 4, (uint32_t)(v >> 32)); }

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
	return -1;
}

/* Absolute position that a self-relative offset field points at. */
static uint64_t target(const uint32_t *hdr, gxp_field f)
{
	return (uint64_t)gxp_fields[f].offset + hdr[f];
}

/* Where the code starts and the primary program begins, from the layout
 * rules R3/R4 (see the top of this file). */
uint64_t gxp_primary_offset(const gxp_program *p)
{
	uint64_t v_end = GXP_HEADER_SIZE + p->header_extra_len + p->varyings_fixed_len +
	                 (p->is_fragment ? 16ull * p->frag_input_count : 0);
	uint32_t phases = p->hdr[H_PRIMARY_PHASE_COUNT] ? p->hdr[H_PRIMARY_PHASE_COUNT] : 1;
	return v_end + 8ull * p->secondary_count + 4ull * phases;
}

static void *dup_bytes(const void *src, size_t n)
{
	void *d = malloc(n ? n : 1);
	if (d && n)
		memcpy(d, src, n);
	return d;
}

/* ---- parse ---- */

#define NEED(cond, ...) do { if (!(cond)) { gxp_free(p); return fail(err, errlen, __VA_ARGS__); } } while (0)

int gxp_parse(gxp_program *p, const uint8_t *buf, size_t len, char *err, size_t errlen)
{
	memset(p, 0, sizeof(*p));

	NEED(len >= GXP_HEADER_SIZE, "file is %zu bytes, smaller than the 0x98-byte header", len);
	NEED(memcmp(buf, "GXP\0", 4) == 0, "bad magic, not a GXP file");

	for (int i = 0; i < H_FIELD_COUNT; i++)
		p->hdr[i] = rd(buf + gxp_fields[i].offset, gxp_fields[i].size);

	uint32_t size = p->hdr[H_SIZE];
	NEED(size <= len, "size field 0x%x is past the end of the file (0x%zx)", size, len);

	/* R1, R2: header then varyings */
	uint64_t v = target(p->hdr, H_VARYINGS_OFFSET);
	NEED(v >= GXP_HEADER_SIZE && v <= size, "R1: varyings block at 0x%llx is not after the header", (unsigned long long)v);
	p->header_extra_len = (size_t)(v - GXP_HEADER_SIZE);
	p->header_extra = dup_bytes(buf + GXP_HEADER_SIZE, p->header_extra_len);

	p->is_fragment = p->hdr[H_PROGRAM_FLAGS] & 1;
	uint64_t v_end;
	if (p->is_fragment) {
		p->varyings_fixed_len = 20;
		NEED(v + 20 <= size, "R2: fragment varyings block runs past size");
		memcpy(p->varyings_fixed, buf + v, 20);
		uint32_t count = rd(buf + v + 12, 2);
		uint32_t desc_rel = rd(buf + v + 16, 4);
		NEED(desc_rel == 4, "R2: fragment input descriptor offset is %u, expected 4", desc_rel);
		NEED(v + 20 + 16ull * count <= size, "R2: fragment input descriptors run past size");
		p->frag_input_count = count;
		p->frag_inputs = calloc(count ? count : 1, sizeof(gxp_frag_input));
		for (uint32_t i = 0; i < count; i++) {
			const uint8_t *d = buf + v + 20 + 16 * i;
			p->frag_inputs[i].input_word = rd(d, 4);
			p->frag_inputs[i].texture_index = rd(d + 4, 4);
			p->frag_inputs[i].iterator_bits = rd(d + 8, 4);
			p->frag_inputs[i].sampler_bits = rd(d + 12, 4);
		}
		v_end = v + 20 + 16ull * count;
	} else {
		/* 32 bytes, or 28 when the code starts at +28 (vita2d's GXP 1.4
		 * vertex shaders: the phase table takes the place of the two
		 * semantic offsets, which are then 0). */
		NEED(v + 32 <= size, "R2: vertex varyings block runs past size");
		p->varyings_fixed_len = target(p->hdr, H_SECONDARY_OFFSET) == v + 28 ? 28 : 32;
		memcpy(p->varyings_fixed, buf + v, p->varyings_fixed_len);
		v_end = v + p->varyings_fixed_len;
	}

	/* R3, R4: code blocks */
	uint32_t n = p->hdr[H_SECONDARY_INSTR_COUNT];
	uint32_t m = p->hdr[H_PRIMARY_INSTR_COUNT];
	uint64_t prim = target(p->hdr, H_PRIMARY_OFFSET);
	uint64_t s_start = target(p->hdr, H_SECONDARY_OFFSET);
	uint64_t s_end = target(p->hdr, H_PHASE_ENTRIES_OFFSET);

	uint32_t phases = p->hdr[H_PRIMARY_PHASE_COUNT] ? p->hdr[H_PRIMARY_PHASE_COUNT] : 1;
	uint64_t want_start = v_end;
	uint64_t want_prim = want_start + 8ull * n + 4ull * phases;
	NEED(s_start == want_start, "R3: secondary program at 0x%llx, expected 0x%llx", (unsigned long long)s_start, (unsigned long long)want_start);
	NEED(prim == want_prim, "R3: primary program at 0x%llx, expected 0x%llx", (unsigned long long)prim, (unsigned long long)want_prim);
	NEED(s_start + 8ull * n == s_end, "R4: phase table at 0x%llx, expected right after %u secondary instructions", (unsigned long long)s_end, n);
	NEED(s_end + 4ull * phases <= size && rd(buf + s_end, 4) == 0, "phase entry table at 0x%llx does not say phase 0 starts at instruction 0",
	     (unsigned long long)s_end);
	NEED(n == 0 || s_start >= v_end, "R4: secondary program overlaps the varyings block");
	NEED(prim + 8ull * m <= size, "primary program runs past size");

	p->secondary_count = n;
	p->secondary = calloc(n ? n : 1, 8);
	for (uint32_t i = 0; i < n; i++)
		p->secondary[i] = rd64(buf + s_start + 8 * i);
	p->primary_count = m;
	p->primary = calloc(m ? m : 1, 8);
	for (uint32_t i = 0; i < m; i++)
		p->primary[i] = rd64(buf + prim + 8 * i);

	/* bytes in [v_end, prim) that are not secondary code */
	p->code_gap = malloc(prim - v_end + 1);
	for (uint64_t a = v_end; a < prim; a++) {
		if (n && a >= s_start && a < s_end)
			continue;
		p->code_gap[p->code_gap_len++] = buf[a];
	}

	/* R5: tables */
	uint64_t t = prim + 8ull * m;
	NEED(p->hdr[H_LITERAL_BUFFER_COUNT] == 0, "literal_buffer_count is %u; nonzero not seen yet, layout unknown", p->hdr[H_LITERAL_BUFFER_COUNT]);

#define TABLE(field_off, field_cnt, ptr, entsz, label, READ)                                         \
	do {                                                                                          \
		uint64_t at = target(p->hdr, field_off);                                              \
		uint32_t c = p->hdr[field_cnt];                                                       \
		NEED(at == t, "R5: %s at 0x%llx, expected 0x%llx", label, (unsigned long long)at,    \
		     (unsigned long long)t);                                                          \
		NEED(t + (uint64_t)entsz * c <= size, "%s run past size", label);                     \
		ptr = calloc(c ? c : 1, sizeof(*ptr));                                                \
		for (uint32_t i = 0; i < c; i++) {                                                    \
			const uint8_t *e = buf + t + (uint64_t)entsz * i;                             \
			READ;                                                                         \
		}                                                                                     \
		t += (uint64_t)entsz * c;                                                             \
	} while (0)

	TABLE(H_LITERAL_OFFSET, H_LITERAL_COUNT, p->literals, 8, "literals",
	      { p->literals[i].offset = rd(e, 4); p->literals[i].data = rd(e + 4, 4); });
	/* the (empty) literal buffer data points right after the literals */
	NEED(target(p->hdr, H_LITERAL_BUFFER_DATA_OFFSET) == t, "R5: literal buffer data at 0x%llx, expected 0x%llx",
	     (unsigned long long)target(p->hdr, H_LITERAL_BUFFER_DATA_OFFSET), (unsigned long long)t);
	TABLE(H_DEP_SAMPLER_OFFSET, H_DEP_SAMPLER_COUNT, p->dep_samplers, 4, "dependent samplers",
	      { p->dep_samplers[i].resource_index_layout_offset = rd(e, 2); p->dep_samplers[i].sa_offset = rd(e + 2, 2); });
	TABLE(H_TB_DEP_SAMPLER_OFFSET, H_TB_DEP_SAMPLER_COUNT, p->tb_dep_samplers, 4, "texture-buffer dependent samplers",
	      { p->tb_dep_samplers[i].resource_index_layout_offset = rd(e, 2); p->tb_dep_samplers[i].sa_offset = rd(e + 2, 2); });
	TABLE(H_CONTAINER_OFFSET, H_CONTAINER_COUNT, p->containers, 8, "containers",
	      { p->containers[i].index = rd(e, 2); p->containers[i].src_offset = rd(e + 2, 2);
	        p->containers[i].base_sa_offset = rd(e + 4, 2); p->containers[i].size_in_f32 = rd(e + 6, 2); });
	TABLE(H_UNIFORM_BUFFER_OFFSET, H_UNIFORM_BUFFER_COUNT, p->uniform_buffers, 8, "uniform buffers",
	      { p->uniform_buffers[i].reside_buffer = rd(e, 2); p->uniform_buffers[i].ldst_base_offset = rd(e + 2, 2);
	        p->uniform_buffers[i].ldst_base_value = rd(e + 4, 4); });

	uint64_t params_at = t;
	TABLE(H_PARAMETERS_OFFSET, H_PARAMETER_COUNT, p->params, 16, "parameters",
	      { p->params[i].category = e[4] & 15; p->params[i].type = e[4] >> 4;
	        p->params[i].component_count = e[5] & 15; p->params[i].container_index = e[5] >> 4;
	        p->params[i].semantic = e[6]; p->params[i].semantic_index = e[7];
	        p->params[i].array_size = rd(e + 8, 4); p->params[i].resource_index = rd(e + 12, 4); });
#undef TABLE

	/* R6a: GXP 1.5 texture query block. The header word at 0x98 (self-relative,
	 * named by sgxl) points right after the parameters when it is nonzero; the
	 * block runs up to the first name string and is kept raw. */
	if (p->header_extra_len >= 4 && rd(buf + GXP_HEADER_SIZE, 4) != 0) {
		uint64_t q = GXP_HEADER_SIZE + (uint64_t)rd(buf + GXP_HEADER_SIZE, 4);
		NEED(q == t, "R6: texture query block at 0x%llx, expected 0x%llx", (unsigned long long)q, (unsigned long long)t);
		uint64_t q_end = size;
		if (p->hdr[H_PARAMETER_COUNT])
			q_end = params_at + (uint64_t)(int64_t)(int32_t)rd(buf + params_at, 4);
		NEED(q_end > t && q_end <= size, "R6: texture query block has no room before the names");
		p->texture_query_len = (size_t)(q_end - t);
		p->texture_query = dup_bytes(buf + t, p->texture_query_len);
		t = q_end;
	}

	/* R6: strings in parameter order */
	for (uint32_t i = 0; i < p->hdr[H_PARAMETER_COUNT]; i++) {
		uint64_t ent = params_at + 16ull * i;
		int32_t rel = (int32_t)rd(buf + ent, 4);
		uint64_t name_at = ent + (int64_t)rel;
		NEED(name_at == t, "R6: name of parameter %u at 0x%llx, expected 0x%llx", i,
		     (unsigned long long)name_at, (unsigned long long)t);
		const uint8_t *nul = memchr(buf + t, 0, size - t);
		NEED(nul != NULL, "R6: name of parameter %u has no terminating NUL before size", i);
		size_t l = (size_t)(nul - (buf + t));
		p->params[i].name = dup_bytes(buf + t, l + 1);
		t += l + 1;
	}
	NEED(t == size, "R6: strings end at 0x%llx but size is 0x%x", (unsigned long long)t, size);

	/* R7 */
	p->tail_len = len - size;
	p->tail = dup_bytes(buf + size, p->tail_len);
	return 0;
}
#undef NEED

/* ---- write ---- */

int gxp_write(const gxp_program *p, uint8_t **out, size_t *outlen, char *err, size_t errlen)
{
	uint32_t hdr[H_FIELD_COUNT];
	memcpy(hdr, p->hdr, sizeof(hdr));

	uint32_t n = p->secondary_count, m = p->primary_count;
	uint32_t np = hdr[H_PARAMETER_COUNT];

	/* lay out */
	uint64_t v = GXP_HEADER_SIZE + p->header_extra_len;
	uint64_t v_end = v + p->varyings_fixed_len + (p->is_fragment ? 16ull * p->frag_input_count : 0);
	uint32_t phases = hdr[H_PRIMARY_PHASE_COUNT] ? hdr[H_PRIMARY_PHASE_COUNT] : 1;
	uint64_t prim = gxp_primary_offset(p);
	if (prim < v_end || prim - v_end != 8ull * n + p->code_gap_len)
		return fail(err, errlen, "R3: %zu gap bytes do not fill the space before the primary program", p->code_gap_len);
	uint64_t s_end = prim - 4ull * phases, s_start = s_end - 8ull * n;
	if (n && s_start < v_end)
		return fail(err, errlen, "R4: no known place for %u secondary instructions here", n);

	uint64_t t = prim + 8ull * m;
	uint64_t lit = t;                        t += 8ull * hdr[H_LITERAL_COUNT];
	uint64_t dep = t;                        t += 4ull * hdr[H_DEP_SAMPLER_COUNT];
	uint64_t tbd = t;                        t += 4ull * hdr[H_TB_DEP_SAMPLER_COUNT];
	uint64_t con = t;                        t += 8ull * hdr[H_CONTAINER_COUNT];
	uint64_t ub = t;                         t += 8ull * hdr[H_UNIFORM_BUFFER_COUNT];
	uint64_t par = t;                        t += 16ull * np;
	uint64_t tq = t;                         t += p->texture_query_len;
	uint64_t str = t;
	for (uint32_t i = 0; i < np; i++)
		t += strlen(p->params[i].name) + 1;
	uint64_t size = t;
	uint64_t total = size + p->tail_len;
	if (total > 0xffffffffull)
		return fail(err, errlen, "program too large");

	/* derived header fields */
#define REL(f, abs) hdr[f] = (uint32_t)((abs) - gxp_fields[f].offset)
	hdr[H_SIZE] = (uint32_t)size;
	REL(H_VARYINGS_OFFSET, v);
	hdr[H_PRIMARY_INSTR_COUNT] = m;       REL(H_PRIMARY_OFFSET, prim);
	hdr[H_SECONDARY_INSTR_COUNT] = n;     REL(H_SECONDARY_OFFSET, s_start); REL(H_PHASE_ENTRIES_OFFSET, s_end);
	REL(H_LITERAL_BUFFER_DATA_OFFSET, lit + 8ull * hdr[H_LITERAL_COUNT]);
	REL(H_LITERAL_OFFSET, lit);
	REL(H_DEP_SAMPLER_OFFSET, dep);
	REL(H_TB_DEP_SAMPLER_OFFSET, tbd);
	REL(H_CONTAINER_OFFSET, con);
	REL(H_UNIFORM_BUFFER_OFFSET, ub);
	REL(H_PARAMETERS_OFFSET, par);
#undef REL

	uint8_t *b = calloc(total ? total : 1, 1);
	if (!b)
		return fail(err, errlen, "out of memory");

	for (int i = 0; i < H_FIELD_COUNT; i++)
		wr(b + gxp_fields[i].offset, gxp_fields[i].size, hdr[i]);
	memcpy(b + GXP_HEADER_SIZE, p->header_extra, p->header_extra_len);
	if (p->texture_query_len) {
		if (p->header_extra_len < 4) {
			free(b);
			return fail(err, errlen, "a texture query block needs the 4-byte header word at 0x98 (.header_extra)");
		}
		wr(b + GXP_HEADER_SIZE, 4, (uint32_t)(tq - GXP_HEADER_SIZE));
		memcpy(b + tq, p->texture_query, p->texture_query_len);
	}

	memcpy(b + v, p->varyings_fixed, p->varyings_fixed_len);
	if (p->is_fragment) {
		wr(b + v + 12, 2, p->frag_input_count);
		wr(b + v + 16, 4, 4);
		for (uint32_t i = 0; i < p->frag_input_count; i++) {
			uint8_t *d = b + v + 20 + 16 * i;
			wr(d, 4, p->frag_inputs[i].input_word);
			wr(d + 4, 4, p->frag_inputs[i].texture_index);
			wr(d + 8, 4, p->frag_inputs[i].iterator_bits);
			wr(d + 12, 4, p->frag_inputs[i].sampler_bits);
		}
	}

	for (uint32_t i = 0; i < n; i++)
		wr64(b + s_start + 8 * i, p->secondary[i]);
	size_t g = 0;
	for (uint64_t a = v_end; a < prim; a++) {
		if (n && a >= s_start && a < s_end)
			continue;
		b[a] = p->code_gap[g++];
	}
	for (uint32_t i = 0; i < m; i++)
		wr64(b + prim + 8 * i, p->primary[i]);

	for (uint32_t i = 0; i < hdr[H_LITERAL_COUNT]; i++) {
		wr(b + lit + 8 * i, 4, p->literals[i].offset);
		wr(b + lit + 8 * i + 4, 4, p->literals[i].data);
	}
	for (uint32_t i = 0; i < hdr[H_DEP_SAMPLER_COUNT]; i++) {
		wr(b + dep + 4 * i, 2, p->dep_samplers[i].resource_index_layout_offset);
		wr(b + dep + 4 * i + 2, 2, p->dep_samplers[i].sa_offset);
	}
	for (uint32_t i = 0; i < hdr[H_TB_DEP_SAMPLER_COUNT]; i++) {
		wr(b + tbd + 4 * i, 2, p->tb_dep_samplers[i].resource_index_layout_offset);
		wr(b + tbd + 4 * i + 2, 2, p->tb_dep_samplers[i].sa_offset);
	}
	for (uint32_t i = 0; i < hdr[H_CONTAINER_COUNT]; i++) {
		uint8_t *e = b + con + 8 * i;
		wr(e, 2, p->containers[i].index);
		wr(e + 2, 2, p->containers[i].src_offset);
		wr(e + 4, 2, p->containers[i].base_sa_offset);
		wr(e + 6, 2, p->containers[i].size_in_f32);
	}
	for (uint32_t i = 0; i < hdr[H_UNIFORM_BUFFER_COUNT]; i++) {
		uint8_t *e = b + ub + 8 * i;
		wr(e, 2, p->uniform_buffers[i].reside_buffer);
		wr(e + 2, 2, p->uniform_buffers[i].ldst_base_offset);
		wr(e + 4, 4, p->uniform_buffers[i].ldst_base_value);
	}
	uint64_t s = str;
	for (uint32_t i = 0; i < np; i++) {
		const gxp_param *q = &p->params[i];
		uint8_t *e = b + par + 16 * i;
		wr(e, 4, (uint32_t)(int32_t)(s - (par + 16 * i)));
		e[4] = (uint8_t)((q->category & 15) | (q->type << 4));
		e[5] = (uint8_t)((q->component_count & 15) | (q->container_index << 4));
		e[6] = q->semantic;
		e[7] = q->semantic_index;
		wr(e + 8, 4, q->array_size);
		wr(e + 12, 4, q->resource_index);
		size_t l = strlen(q->name) + 1;
		memcpy(b + s, q->name, l);
		s += l;
	}
	memcpy(b + size, p->tail, p->tail_len);

	*out = b;
	*outlen = (size_t)total;
	return 0;
}

void gxp_free(gxp_program *p)
{
	if (p->params)
		for (uint32_t i = 0; i < p->hdr[H_PARAMETER_COUNT]; i++)
			free(p->params[i].name);
	free(p->header_extra); free(p->texture_query); free(p->frag_inputs); free(p->secondary); free(p->primary);
	free(p->code_gap); free(p->literals); free(p->dep_samplers); free(p->tb_dep_samplers);
	free(p->containers); free(p->uniform_buffers); free(p->params); free(p->tail);
	memset(p, 0, sizeof(*p));
}

/* ---- dump ---- */

static const char *status_tag(gxp_status s)
{
	return s == GXP_KNOWN ? "known  " : s == GXP_NAMED ? "named  " : "UNKNOWN";
}

static const char *category_name(unsigned c)
{
	static const char *n[] = { "attribute", "uniform", "sampler", "aux_surface", "uniform_buffer" };
	return c < 5 ? n[c] : "UNKNOWN";
}

static const char *type_name(unsigned t)
{
	static const char *n[] = { "f32", "f16", "c10", "u32", "s32", "u16", "s16", "u8", "s8", "aggregate" };
	return t < 10 ? n[t] : "UNKNOWN";
}

static const char *semantic_name(unsigned s)
{
	static const char *n[] = { "none", "attr", "bcol", "binormal", "blendindices", "blendweight", "color",
		"diffuse", "fogcoord", "normal", "pointsize", "position", "specular", "tangent", "texcoord",
		"index", "instance" };
	return s < 17 ? n[s] : "UNKNOWN";
}

/* Opcode group = top 5 bits. Labels only for the groups vita2d uses,
 * as named in our research notes. Decoding comes in phase 2. */
static const char *group_label(unsigned g)
{
	switch (g) {
	case 1:  return "v32nmad";
	case 3:  return "vmad/vdp";
	case 7:  return "vmov";
	case 8:  return "vpck";
	case 31: return "special";
	default: return "?";
	}
}

static void dump_code(FILE *f, const char *label, const uint64_t *c, uint32_t count, uint64_t at)
{
	fprintf(f, "\n%s program: %u instruction%s at 0x%llx\n", label, count, count == 1 ? "" : "s", (unsigned long long)at);
	for (uint32_t i = 0; i < count; i++) {
		unsigned g = (unsigned)(c[i] >> 59);
		fprintf(f, "  0x%04llx  %08x %08x  group %2u %s\n", (unsigned long long)(at + 8 * i),
		        (unsigned)(c[i] >> 32), (unsigned)c[i], g, group_label(g));
	}
}

static void dump_program_flags(FILE *f, uint32_t fl, int is_fragment)
{
	static const struct { uint32_t bit; const char *name; } known[] = {
		{ 0, "FRAGMENT (confirmed)" }, { 1, "PER_INSTANCE_MODE (Vita3K only)" }, { 3, "DISCARD_USED" },
		{ 4, "DEPTH_REPLACE" }, { 5, "SPRITECOORD_USED" }, { 6, "NATIVECOLOR_USED" },
		{ 7, "FRAGCOLOR_USED" }, { 8, "NATIVECOLOR_MSAA2X" }, { 9, "NATIVECOLOR_MSAA4X" },
		{ 14, "BUFFER_STORE (Vita3K unsure)" }, { 16, "OUTPUT_UNDEFINED (Vita3K and sgxl agree)" },
		{ 17, "INDEX_USED (Vita3K) or INSTANCED (sgxl): sources disagree" },
		{ 18, "INSTANCE_USED (Vita3K) or INDEXED (sgxl): sources disagree" },
	};
	for (unsigned b = 0; b < 32; b++) {
		if (!(fl & (1u << b)))
			continue;
		const char *name = NULL;
		for (size_t k = 0; k < sizeof(known) / sizeof(known[0]); k++)
			if (known[k].bit == b)
				name = known[k].name;
		fprintf(f, "      bit %2u: %s", b, name ? name : "UNKNOWN");
		if (b == 16 && !is_fragment)
			fprintf(f, "  (set on every vertex sample; Vita3K and sgxl both use this name, meaning unclear)");
		if (b == 0 && !is_fragment)
			fprintf(f, "  (vertex)");
		fputc('\n', f);
	}
	if (!(fl & 1))
		fprintf(f, "      bit  0 clear: vertex program\n");
}

void gxp_dump(const gxp_program *p, const uint8_t *buf, size_t len, FILE *f)
{
	(void)buf;
	const uint32_t *h = p->hdr;
	fprintf(f, "GXP %s program, %zu bytes on disk, size field 0x%x\n",
	        p->is_fragment ? "fragment" : "vertex", len, h[H_SIZE]);
	fprintf(f, "Tags: known = confirmed by our round trip or samples, named = Vita3K's name\n"
	           "(not yet confirmed by us), UNKNOWN = meaning not understood.\n"
	           "Fields marked * are recomputed by the writer from the layout.\n");

	fprintf(f, "\nHeader (0x00 to 0x98)\n");
	for (int i = 0; i < H_FIELD_COUNT; i++) {
		const gxp_field_info *fi = &gxp_fields[i];
		char val[48];
		if (fi->role == GXP_DERIVED && strstr(fi->name, "offset") && i != H_SIZE)
			snprintf(val, sizeof(val), "0x%x -> 0x%llx", h[i], (unsigned long long)(fi->offset + (uint64_t)h[i]));
		else
			snprintf(val, sizeof(val), "0x%x", h[i]);
		fprintf(f, "  0x%02x %-30s%c %-20s [%s]%s%s\n", fi->offset, fi->name,
		        fi->role == GXP_DERIVED ? '*' : ' ', val, status_tag(fi->status),
		        fi->note ? "  " : "", fi->note ? fi->note : "");
		if (i == H_PROGRAM_FLAGS)
			dump_program_flags(f, h[i], p->is_fragment);
	}
	if (p->header_extra_len)
		fprintf(f, "  %zu extra header bytes after 0x98 [UNKNOWN]\n", p->header_extra_len);

	uint64_t v = GXP_HEADER_SIZE + p->header_extra_len;
	const uint8_t *vf = p->varyings_fixed;
	fprintf(f, "\nVaryings block at 0x%llx (%zu fixed bytes)\n", (unsigned long long)v, p->varyings_fixed_len);
	if (p->is_fragment) {
		fprintf(f, "  +0x00 unk0[8]                 %02x %02x %02x %02x %02x %02x %02x %02x [UNKNOWN]\n",
		        vf[0], vf[1], vf[2], vf[3], vf[4], vf[5], vf[6], vf[7]);
		fprintf(f, "  +0x08 output_reg              0x%04x [named, sgxl] (output register, 16 bits)\n", rd(vf + 8, 2));
		fprintf(f, "  +0x0a output_param_type       %u (%s) [named]\n", vf[10], type_name(vf[10]));
		fprintf(f, "  +0x0b output_comp_count       %u [named]\n", vf[11]);
		fprintf(f, "  +0x0c input_count*            %u [known]\n", rd(vf + 12, 2));
		fprintf(f, "  +0x0e texture_count           %u [known] (texture-reading inputs; 1 on both texture samples)\n", rd(vf + 14, 2));
		fprintf(f, "  +0x10 input_desc_offset*      %u [known] (descriptors follow at +0x14)\n", rd(vf + 16, 4));
		for (uint32_t i = 0; i < p->frag_input_count; i++) {
			const gxp_frag_input *d = &p->frag_inputs[i];
			unsigned lo = d->input_word & 0xf, hi = (d->input_word >> 12) & 0xf;
			static const char *hi_names[] = { "texcoord0", "texcoord1", "texcoord2", "texcoord3",
				"texcoord4", "texcoord5", "texcoord6", "texcoord7", "texcoord8", "texcoord9",
				"color0", "color1", "fog", "wpos", "?", "none" };
			char lo_s[16];
			snprintf(lo_s, sizeof(lo_s), lo == 0xf ? "none" : "texcoord%u", lo);
			fprintf(f, "  input %u: input_word 0x%08x [known]  (bits 0-3 %s, bits 12-15 %s)\n", i,
			        d->input_word, lo_s, hi_names[hi]);
			fprintf(f, "           texture_index %u, iterator_bits 0x%x, sampler_bits 0x%x [named, sgxl]\n",
			        d->texture_index, d->iterator_bits, d->sampler_bits);
		}
	} else {
		fprintf(f, "  +0x00 attrib_pa_regs          0x%016llx [named] (bitmask of PA registers fed by attributes)\n",
		        (unsigned long long)rd64(vf));
		fprintf(f, "  +0x08 untyped_pa_regs         0x%016llx [named] (PA registers of __regformat attributes, fetched without unpacking)\n", (unsigned long long)rd64(vf + 8));
		uint32_t vo1 = rd(vf + 16, 4), vo2 = rd(vf + 20, 4);
		fprintf(f, "  +0x10 vertex_outputs1         0x%08x [partly known]\n", vo1);
		if (vo1 & 0xff) fprintf(f, "        clip planes 0x%02x\n", vo1 & 0xff);
		if (vo1 & 0x100) fprintf(f, "        bit 8 psize\n");
		if (vo1 & 0x200) fprintf(f, "        bit 9 fog\n");
		if (vo1 & 0x400) fprintf(f, "        bit 10 color1\n");
		if (vo1 & 0x800) fprintf(f, "        bit 11 color0\n");
		if (vo1 & ~0xfffu)
			fprintf(f, "        bits 0x%08x UNKNOWN (bit 12 set in every sample, likely position; top byte = output words in every sample: 4, 6, 8)\n", vo1 & ~0xfffu);
		fprintf(f, "  +0x14 vertex_outputs2         0x%08x [named] (3 bits per texcoord)\n", vo2);
		fprintf(f, "  +0x18 texcoord_pack_format    0x%08x [named]\n", rd(vf + 24, 4));
		if (p->varyings_fixed_len == 32) {
			fprintf(f, "  +0x1c semantic_index_offset   0x%04x [named] (sgxl: instance data)\n", rd(vf + 28, 2));
			fprintf(f, "  +0x1e semantic_instance_offset 0x%04x [named] (sgxl: index data)\n", rd(vf + 30, 2));
		} else
			fprintf(f, "  (28-byte block: the phase entry table sits where the semantic offsets would be)\n");
	}

	uint64_t v_end = v + p->varyings_fixed_len + (p->is_fragment ? 16ull * p->frag_input_count : 0);
	uint64_t prim = (v_end + 8ull * p->secondary_count + 7) & ~7ull;
	uint64_t s_start = prim - 4 - 8ull * p->secondary_count;

	dump_code(f, "Secondary", p->secondary, p->secondary_count, s_start);
	if (p->code_gap_len) {
		int zero = 1;
		for (size_t i = 0; i < p->code_gap_len; i++)
			zero &= p->code_gap[i] == 0;
		fprintf(f, "  %zu %s byte%s before the primary program (the phase entry table, 4 bytes per phase, see 0x4c)\n",
		        p->code_gap_len, zero ? "zero" : "NONZERO", p->code_gap_len == 1 ? "" : "s");
	}
	dump_code(f, "Primary", p->primary, p->primary_count, prim);

	uint64_t t = prim + 8ull * p->primary_count;
	fprintf(f, "\nTables at 0x%llx\n", (unsigned long long)t);
	fprintf(f, "  literals: %u\n", h[H_LITERAL_COUNT]);
	for (uint32_t i = 0; i < h[H_LITERAL_COUNT]; i++) {
		float fv; memcpy(&fv, &p->literals[i].data, 4);
		fprintf(f, "    offset %u, data 0x%08x (%g)\n", p->literals[i].offset, p->literals[i].data, fv);
	}
	fprintf(f, "  dependent samplers: %u\n", h[H_DEP_SAMPLER_COUNT]);
	for (uint32_t i = 0; i < h[H_DEP_SAMPLER_COUNT]; i++)
		fprintf(f, "    resource_index_layout_offset %u, sa_offset %u\n",
		        p->dep_samplers[i].resource_index_layout_offset, p->dep_samplers[i].sa_offset);
	fprintf(f, "  texture-buffer dependent samplers: %u\n", h[H_TB_DEP_SAMPLER_COUNT]);
	fprintf(f, "  containers (secondary DMA: copies into SA registers before the program runs): %u\n", h[H_CONTAINER_COUNT]);
	for (uint32_t i = 0; i < h[H_CONTAINER_COUNT]; i++) {
		const gxp_container *c = &p->containers[i];
		fprintf(f, "    buffer %2u, src_offset %u words [named, sgxl], to sa%u, %u words%s\n",
		        c->index, c->src_offset, c->base_sa_offset, c->size_in_f32,
		        c->index == 14 ? "  (14 = default uniform buffer)" :
		        c->index == 19 ? "  (19 = constant block: literals and buffer addresses)" :
		        c->index < 14 ? "  (uniform buffer)" : "");
	}
	fprintf(f, "  uniform buffers: %u\n", h[H_UNIFORM_BUFFER_COUNT]);
	for (uint32_t i = 0; i < h[H_UNIFORM_BUFFER_COUNT]; i++)
		fprintf(f, "    reside_buffer %u, ldst_base_offset %u, ldst_base_value %d\n",
		        p->uniform_buffers[i].reside_buffer, p->uniform_buffers[i].ldst_base_offset,
		        (int32_t)p->uniform_buffers[i].ldst_base_value);

	fprintf(f, "\nParameters: %u\n", h[H_PARAMETER_COUNT]);
	for (uint32_t i = 0; i < h[H_PARAMETER_COUNT]; i++) {
		const gxp_param *q = &p->params[i];
		if (q->category == 2) {
			/* For samplers, type, count and the semantic byte do not mean what they mean
			 * elsewhere: vita2d's two texture shaders carry semantic 1 and 2. */
			fprintf(f, "  %-12s sampler, bytes 4-6 0x%02x 0x%02x 0x%02x [UNKNOWN for samplers], cube bit %u, array %u, resource %u\n",
			        q->name, (unsigned)(q->category | q->type << 4), (unsigned)(q->component_count | q->container_index << 4),
			        q->semantic, (q->semantic_index >> 4) & 1, q->array_size, q->resource_index);
			continue;
		}
		fprintf(f, "  %-12s %s %s x%u, container %u, semantic %s/%u, array %u, resource %u\n",
		        q->name, category_name(q->category), type_name(q->type), q->component_count,
		        q->container_index, semantic_name(q->semantic), q->semantic_index, q->array_size, q->resource_index);
	}
	if (p->tail_len)
		fprintf(f, "\n%zu padding byte%s after size (to 4-byte alignment)\n", p->tail_len, p->tail_len == 1 ? "" : "s");
}
