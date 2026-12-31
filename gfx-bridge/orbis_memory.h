/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_ORBIS_MEMORY_H
#define POKOPIA_ORBIS_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Log a native snapshot of the direct and flexible memory pools. */
void pokopia_orbis_memory_census(FILE *log, const char *phase);

#if defined(__PROSPERO__)
/* Current process resident bytes, or zero when the kernel record is unavailable. */
uint64_t pokopia_orbis_process_rss_bytes(void);
/* Size of the largest free block of direct memory. */
size_t pokopia_orbis_largest_free(void);
/* Memory kept back for the C heap: give a piece to the system (true when there was one), and take spent pieces again
 * where there is room (returns how many of the four are held). */
bool pokopia_orbis_reserve_spend(void);
unsigned pokopia_orbis_reserve_fill(void);
/* The rest of a log line: how much the C heap holds and what it took from the reserve. */
void pokopia_orbis_heap_brief(FILE *log);
#endif
#ifdef POKOPIA_ORBIS_MEMORY_TRACE
void pokopia_orbis_memory_trace_start(void);
void pokopia_orbis_memory_trace_flush(FILE *log);
#endif

#endif
