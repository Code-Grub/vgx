/*
 * gxptext.h - GXP programs as assembler text and back.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 */
#ifndef GXPTEXT_H
#define GXPTEXT_H

#include "gxp.h"

#include <stdio.h>

/* Write the whole program as text: header directives, tables, parameters,
 * then the secondary and primary programs. Returns the number of
 * instructions that had to be written as raw .inst lines. */
int gxp_to_text(const gxp_program *p, FILE *f, const char *source_name);

/* Build a program from text written by gxp_to_text (or by hand).
 * Returns 0 on success; on failure err names the line and the problem.
 * Free the result with gxp_free. */
int gxp_from_text(const char *text, gxp_program *p, char *err, size_t errlen);

#endif
