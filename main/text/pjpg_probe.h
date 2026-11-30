#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t cycles, blocks, dc_only, pie, wide;
} pjpg_detail_probe_t;

/* Diagnostic build only. Call from the reader task between decodes. */
void pjpg_detail_probe_reset(bool use_pie);
pjpg_detail_probe_t pjpg_detail_probe_read(void);
