/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef POKOPIA_HTTPS_H
#define POKOPIA_HTTPS_H

#include <stdbool.h>
#include <stddef.h>

/* One HTTP(S) request through the PS5's HTTP library; blocking. Returns the HTTP status (0: there was no answer, and
 * error says why). The body of the answer (at most `limit` bytes, followed by a 0) is in *out (free it). */
int pokopia_https(const char *method, const char *url, const char *content_type, const void *body, size_t body_size,
                  bool follow_redirects, size_t limit, char **out, size_t *out_size, char *error, size_t error_room);

#endif
