#ifndef FLY_CSV_H
#define FLY_CSV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct fly_csv_row {
    char **fields;
    size_t count;
} fly_csv_row_t;

typedef struct fly_csv_table {
    fly_csv_row_t *rows;
    size_t row_count;
} fly_csv_table_t;

/* Parse RFC-4180 CSV (or TSV if delim == '\t'). Handles quoted fields, escaped "" quotes,
 * embedded newlines/delimiters, and CRLF or LF line endings.
 * Pass max_rows = 0 for unlimited. Caller frees with fly_csv_free(). */
bool fly_csv_parse(const char *src, size_t len, char delim, size_t max_rows, fly_csv_table_t *out);

void fly_csv_free(fly_csv_table_t *table);

/* Append one RFC-4180 CSV field (quoting automatically when needed) to a heap buffer.
 * Caller manages *buf, *len, *cap (pass initialized to NULL/0/0; free(*buf) when done). */
bool fly_csv_append_field(char **buf, size_t *len, size_t *cap,
                          const char *field, size_t field_len, char delim, bool leading_delim);

#ifdef __cplusplus
}
#endif

#endif /* FLY_CSV_H */
