#ifndef RP2ATU_ARGS_H
#define RP2ATU_ARGS_H

#include <stdbool.h>
#include <stdint.h>

/* Splits `line` in place at spaces/tabs; returns argc (at most `max`, the rest is dropped). */
int ru_args_split(char *line, char **argv, int max);

/* Parses decimal or 0x... hex, with an optional k/K (x1024) or m/M (x1048576) suffix. False on garbage or overflow. */
bool ru_args_u32(const char *s, uint32_t *out);

#endif
