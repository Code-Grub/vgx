/*
 * gxp.h - read and write PS Vita GXP shader program files.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Written from scratch. Field names follow the names Vita3K uses in its
 * types.h where one exists (facts about the format, no code copied).
 * Fields we cannot explain are kept as raw values and marked unknown.
 *
 * The writer does not copy the input. It lays the file out again from the
 * parsed structures, recomputing every offset and count in the header, so a
 * byte-for-byte match proves the layout rules below hold for that file.
 */
#ifndef GXP_H
#define GXP_H

#include <stddef.h>
#include <stdint.h>

#define GXP_HEADER_SIZE 0x98u

/* How well a header field is understood. */
typedef enum {
	GXP_KNOWN,   /* meaning confirmed by the files we have */
	GXP_NAMED,   /* Vita3K's name, not yet confirmed by us */
	GXP_UNKNOWN  /* no idea, or the name does not fit what we see */
} gxp_status;

/* What the writer does with a header field. */
typedef enum {
	GXP_KEEP,    /* written back as parsed */
	GXP_DERIVED  /* recomputed by the writer from the layout */
} gxp_role;

typedef enum {
	H_MAGIC, H_MAJOR, H_MINOR, H_SDK_VERSION, H_SIZE,
	H_BINARY_GUID, H_SOURCE_GUID, H_PROGRAM_FLAGS, H_BUFFER_FLAGS,
	H_TEXUNIT_FLAGS0, H_TEXUNIT_FLAGS1,
	H_PARAMETER_COUNT, H_PARAMETERS_OFFSET, H_VARYINGS_OFFSET,
	H_PRIMARY_REG_COUNT, H_SECONDARY_REG_COUNT, H_TEMP_REG_COUNT1,
	H_TEMP_REG_COUNT2, H_PRIMARY_PHASE_COUNT,
	H_PRIMARY_INSTR_COUNT, H_PRIMARY_OFFSET,
	H_SECONDARY_INSTR_COUNT, H_SECONDARY_OFFSET, H_PHASE_ENTRIES_OFFSET,
	H_SCRATCH_BUFFER_COUNT, H_THREAD_BUFFER_COUNT, H_LITERAL_BUFFER_COUNT,
	H_DATA_BUFFER_COUNT, H_TEXTURE_BUFFER_COUNT,
	H_DEFAULT_UNIFORM_BUFFER_COUNT,
	H_LITERAL_BUFFER_DATA_OFFSET, H_UNK_0X6C,
	H_LITERAL_COUNT, H_LITERAL_OFFSET,
	H_UNIFORM_BUFFER_COUNT, H_UNIFORM_BUFFER_OFFSET,
	H_DEP_SAMPLER_COUNT, H_DEP_SAMPLER_OFFSET,
	H_TB_DEP_SAMPLER_COUNT, H_TB_DEP_SAMPLER_OFFSET,
	H_CONTAINER_COUNT, H_CONTAINER_OFFSET,
	H_FIELD_COUNT
} gxp_field;

typedef struct {
	const char *name;
	uint32_t    offset; /* byte offset in the file */
	uint32_t    size;   /* 1, 2 or 4 bytes */
	gxp_status  status;
	gxp_role    role;
	const char *note;
} gxp_field_info;

extern const gxp_field_info gxp_fields[H_FIELD_COUNT];

typedef struct {
	char    *name;
	uint8_t  category;        /* 0 attribute, 1 uniform, 2 sampler, 3 aux surface, 4 uniform buffer */
	uint8_t  type;            /* 0 f32, 1 f16, 2 c10, 3 u32, 4 s32, 5 u16, 6 s16, 7 u8, 8 s8, 9 aggregate */
	uint8_t  component_count;
	uint8_t  container_index;
	uint8_t  semantic;
	uint8_t  semantic_index;
	uint32_t array_size;
	uint32_t resource_index;
} gxp_param;

typedef struct { uint16_t index, src_offset, base_sa_offset, size_in_f32; } gxp_container;
typedef struct { uint32_t offset, data; } gxp_literal;
typedef struct { uint16_t reside_buffer, ldst_base_offset; uint32_t ldst_base_value; } gxp_uniform_buffer;
typedef struct { uint16_t resource_index_layout_offset, sa_offset; } gxp_dep_sampler;
typedef struct { uint32_t input_word, texture_index, iterator_bits, sampler_bits; } gxp_frag_input;

typedef struct {
	uint32_t hdr[H_FIELD_COUNT];

	/* Header bytes past 0x98 and before the varyings block (none so far). */
	uint8_t  *header_extra;
	size_t    header_extra_len;

	/* Varyings block. Vertex: 32 fixed bytes. Fragment: 20 fixed bytes,
	 * then one 16-byte input descriptor per varying. The writer rewrites
	 * the fragment descriptor offset (bytes 16..19) and count (12..13). */
	int       is_fragment;
	uint8_t   varyings_fixed[32];
	size_t    varyings_fixed_len;
	gxp_frag_input *frag_inputs;
	uint32_t  frag_input_count;

	uint64_t *secondary;      /* secondary program (runs once per draw) */
	uint32_t  secondary_count;
	uint64_t *primary;        /* primary program (runs per vertex/fragment) */
	uint32_t  primary_count;

	/* Bytes between the varyings block and the primary program that are not
	 * secondary code: the phase entry table (4 bytes per phase; none in GXP
	 * 1.4 vertex files, where the table overlaps the varyings block). */
	uint8_t  *code_gap;
	size_t    code_gap_len;

	gxp_literal        *literals;
	gxp_dep_sampler    *dep_samplers;
	gxp_dep_sampler    *tb_dep_samplers;
	gxp_container      *containers;
	gxp_uniform_buffer *uniform_buffers;
	gxp_param          *params;

	/* GXP 1.5 texture query block between the parameters and the names,
	 * pointed at by the header word at 0x98 (kept raw; empty if none). */
	uint8_t  *texture_query;
	size_t    texture_query_len;

	/* Bytes after the size field's end (alignment padding). */
	uint8_t  *tail;
	size_t    tail_len;
} gxp_program;

/* Parse a GXP file. Returns 0 on success. On failure, writes a message
 * into err (which names the layout rule that did not hold). */
int  gxp_parse(gxp_program *p, const uint8_t *buf, size_t len, char *err, size_t errlen);

/* Lay the program out again. Allocates *out. Returns 0 on success. */
/* Offset of the primary program under layout rules R3/R4. */
uint64_t gxp_primary_offset(const gxp_program *p);
int  gxp_write(const gxp_program *p, uint8_t **out, size_t *outlen, char *err, size_t errlen);

void gxp_free(gxp_program *p);

/* Readable listing of the file layout. */
#include <stdio.h>
void gxp_dump(const gxp_program *p, const uint8_t *buf, size_t len, FILE *f);

#endif
