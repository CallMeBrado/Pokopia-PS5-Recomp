/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HORIZON_SAVE_STORE_H
#define POKOPIA_HORIZON_SAVE_STORE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define HZN_SAVE_PATH_MAX 512
#define HZN_SAVE_TITLE_ID UINT64_C(0x0400a3a01ee4c000)
/* Fixed account save quotas supported by this title's host backend. */
#define HZN_SAVE_ACCOUNT_DATA_LIMIT INT64_C(0x4000000)
#define HZN_SAVE_ACCOUNT_JOURNAL_LIMIT INT64_C(0x4000000)

/* 1.5.1, issue #19: as on a Switch, a change to the save counts only once it is committed. Until then changed files
 * are copies in <root>/pending; the commit records what to switch, then moves the copies into place. A run cut off
 * before the record leaves the last save as it was; after it, the next run finishes the switch. (Not on Windows.) */

/* Changes when a file's place may have changed (staged, committed): streams opened before are to be opened again. */
uint32_t hzn_save_generation(void);
/* Changes when a commit starts to move files into the save (odd until it is done). Read by the backup thread. */
unsigned hzn_save_commits(void);
/* Puts the files of the folder from (G00, S00, ...) in place of the whole save, as one commit. */
uint32_t hzn_save_replace(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *from);
/* Where a commit that was cut off is reported; may be NULL. */
extern FILE *hzn_save_log;

/* The title owns root, and its immediate parent is already provisioned. */
uint32_t hzn_save_ensure_account(const char *root, uint64_t uid_hi, uint64_t uid_lo);
uint32_t hzn_save_open_account(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                               char path[HZN_SAVE_PATH_MAX]);
uint32_t hzn_save_account_size(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                               int64_t *normal, int64_t *journal);
uint32_t hzn_save_create_directory(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                                   const char *guest_path);
uint32_t hzn_save_create_file(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                              const char *guest_path, uint64_t size);
uint32_t hzn_save_get_entry_type(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                                 const char *guest_path, uint32_t *type);
uint32_t hzn_save_free_space(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                             const char *guest_path, uint64_t *bytes);
uint32_t hzn_save_open_read(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                            const char *guest_path, FILE **stream);

uint32_t hzn_save_open_write(const char *root, uint64_t uid_hi, uint64_t uid_lo,
                             const char *guest_path, FILE **stream);
uint32_t hzn_save_write_file(const char *root, uint64_t uid_hi, uint64_t uid_lo, FILE *stream,
                             uint64_t offset, const void *data, size_t bytes, bool allow_append, bool flush);
uint32_t hzn_save_flush(FILE *stream);
/* 1.3.2: the save commands a long session reached ("unsupported filesystem command" after 1-4 hours). */
enum { HZN_SAVE_DELETE_EMPTY, HZN_SAVE_DELETE_RECURSIVE, HZN_SAVE_DELETE_CONTENTS };
uint32_t hzn_save_delete_file(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path);
uint32_t hzn_save_delete_directory(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                                   int how);
uint32_t hzn_save_rename(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *from, const char *to,
                         bool directory);
/* Resize an open file (flushed first) through its path: fileno() is not usable on the PS5. */
uint32_t hzn_save_set_size(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                           FILE *stream, uint64_t size);
uint32_t hzn_save_total_space(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                              uint64_t *bytes);
/* created, modified, accessed (POSIX seconds) */
uint32_t hzn_save_timestamps(const char *root, uint64_t uid_hi, uint64_t uid_lo, const char *guest_path,
                             uint64_t times[3]);
uint32_t hzn_save_commit(const char *root, uint64_t uid_hi, uint64_t uid_lo);
/* Every folder and file under root becomes readable and writable by other processes (folders 0777, files 0666),
 * so the console's FTP server can back up, export and replace the save. POSIX only; once at start. Returns the
 * entries changed, or -1 when root cannot be opened. */
int hzn_save_open_permissions(const char *root);

#endif
