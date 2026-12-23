/*
 * usse.h - disassemble and assemble single SGX543 (USSE) instructions.
 *
 * Part of vgx. zlib license, see LICENSE at the project root.
 *
 * Covers the instruction forms found in vita2d's shaders and the test set
 * (see usse.c and the README).
 * Anything else disassembles to a raw ".inst HI LO" line, which the
 * assembler takes back unchanged, so no file is ever lost.
 */
#ifndef USSE_H
#define USSE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* One instruction to text. Writes a single line (no newline) into out.
 * Returns 1 if the instruction was decoded, 0 if it fell back to .inst. */
int usse_disasm(uint64_t inst, char *out, size_t outlen);

/* One line of text to an instruction. Returns 0 on success; on failure
 * writes a message into err. */
int usse_asm(const char *line, uint64_t *inst, char *err, size_t errlen);

/* The scheduling rule from hardware run 6 (confirmed by run 8): i0-i3 are
 * lost when the thread is descheduled, nosched on an instruction covers the
 * gap after the instruction that follows it, and phas can't carry nosched.
 * So when the instruction right after phas writes i0-i3 and more code
 * follows, a nop nosched must come between them. Returns 0 if the program
 * is fine, else -1 with a message naming the instruction. Programs that
 * don't start with phas are not checked. */
int usse_sched_check(const uint64_t *code, size_t n, char *msg, size_t msglen);

/* Print every instruction form we know with its fields and how well each
 * is understood (used for the README table). */
void usse_list_forms(FILE *f);

#endif
