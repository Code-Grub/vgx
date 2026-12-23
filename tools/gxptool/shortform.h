/*
 * shortform.h - write a GXP shader from scratch: named inputs, uniforms,
 * samplers and literals at the top, instructions that use those names.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * The short form is a front end: it lays out every table and header field
 * from the declarations, turns names in the code into registers, and hands
 * the result to the full-form assembler (gxptext.c) as ordinary text. The
 * format and the rules it uses are described in the README ("Writing a
 * shader from scratch").
 */
#ifndef SHORTFORM_H
#define SHORTFORM_H

#include <stddef.h>
#include <stdint.h>

/* Nonzero if the text is short form (its first directive is .shader). */
int gxs_is_short(const char *text);

/* Expand short-form text to full-form text (malloc'd, caller frees).
 * The full form carries comments saying where each value came from.
 * Returns 0 on success; on failure err names the line and the problem. */
int gxs_expand(const char *text, char **full, char *err, size_t errlen);

/* Expand, assemble and lay out. GUIDs that the source does not set are
 * filled with FNV-1a hashes (binary: the file with both GUIDs zero;
 * source: the short-form text). Allocates *out. Returns 0 on success. */
int gxs_assemble(const char *text, uint8_t **out, size_t *outlen, char *err, size_t errlen);

#endif
