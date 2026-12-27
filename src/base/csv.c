#include "fly/csv.h"

#include <stdlib.h>
#include <string.h>

static bool csv_buf_reserve(char **buf, size_t *cap, size_t need) {
    if (need <= *cap) return true;
    size_t ncap = (*cap == 0) ? 64 : *cap;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2) return false;
        ncap *= 2;
    }
    char *nb = realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
    return true;
}

static bool csv_buf_push(char **buf, size_t *len, size_t *cap, char ch) {
    if (!csv_buf_reserve(buf, cap, *len + 2)) return false;
    (*buf)[(*len)++] = ch;
    (*buf)[*len] = '\0';
    return true;
}

static void csv_free_row(fly_csv_row_t *row) {
    if (!row) return;
    for (size_t i = 0; i < row->count; i++) free(row->fields[i]);
    free(row->fields);
    row->fields = nullptr;
    row->count = 0;
}

void fly_csv_free(fly_csv_table_t *table) {
    if (!table) return;
    for (size_t i = 0; i < table->row_count; i++) csv_free_row(&table->rows[i]);
    free(table->rows);
    table->rows = nullptr;
    table->row_count = 0;
}

static bool csv_row_push(fly_csv_row_t *row, size_t *cap, char *field) {
    if (row->count >= *cap) {
        size_t ncap = (*cap == 0) ? 8 : (*cap * 2);
        char **nf = realloc(row->fields, ncap * sizeof(char *));
        if (!nf) { free(field); return false; }
        row->fields = nf;
        *cap = ncap;
    }
    row->fields[row->count++] = field;
    return true;
}

static bool csv_table_push(fly_csv_table_t *t, size_t *cap, fly_csv_row_t row) {
    if (t->row_count >= *cap) {
        size_t ncap = (*cap == 0) ? 16 : (*cap * 2);
        fly_csv_row_t *nr = realloc(t->rows, ncap * sizeof(fly_csv_row_t));
        if (!nr) { csv_free_row(&row); return false; }
        t->rows = nr;
        *cap = ncap;
    }
    t->rows[t->row_count++] = row;
    return true;
}

bool fly_csv_parse(const char *src, size_t len, char delim, size_t max_rows, fly_csv_table_t *out) {
    if (!out) return false;
    out->rows = nullptr;
    out->row_count = 0;
    if (!src || len == 0) return true;
    if (delim == '\0') delim = ',';

    size_t i = 0;
    size_t tcap = 0;
    /* Strip UTF-8 BOM if present. */
    if (len >= 3 && (unsigned char)src[0] == 0xEF &&
        (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        i = 3;
    }

    while (i < len) {
        if (max_rows > 0 && out->row_count >= max_rows) break;
        fly_csv_row_t row = { 0 };
        size_t rcap = 0;
        bool row_done = false;

        while (!row_done) {
            char *fbuf = nullptr;
            size_t flen = 0, fcap = 0;
            if (!csv_buf_reserve(&fbuf, &fcap, 16)) {
                csv_free_row(&row);
                fly_csv_free(out);
                return false;
            }
            fbuf[0] = '\0';

            if (i < len && src[i] == '"') {
                i++; /* opening quote */
                while (i < len) {
                    if (src[i] == '"') {
                        if (i + 1 < len && src[i + 1] == '"') {
                            if (!csv_buf_push(&fbuf, &flen, &fcap, '"')) {
                                free(fbuf); csv_free_row(&row); fly_csv_free(out); return false;
                            }
                            i += 2;
                        } else {
                            i++; /* closing quote */
                            break;
                        }
                    } else {
                        if (!csv_buf_push(&fbuf, &flen, &fcap, src[i++])) {
                            free(fbuf); csv_free_row(&row); fly_csv_free(out); return false;
                        }
                    }
                }
                /* Skip trailing chars until delimiter or newline. */
                while (i < len && src[i] != delim && src[i] != '\n' && src[i] != '\r') i++;
            } else {
                while (i < len && src[i] != delim && src[i] != '\n' && src[i] != '\r') {
                    if (!csv_buf_push(&fbuf, &flen, &fcap, src[i++])) {
                        free(fbuf); csv_free_row(&row); fly_csv_free(out); return false;
                    }
                }
            }

            if (!csv_row_push(&row, &rcap, fbuf)) {
                csv_free_row(&row);
                fly_csv_free(out);
                return false;
            }

            if (i >= len) {
                row_done = true;
            } else if (src[i] == delim) {
                i++;
            } else if (src[i] == '\r') {
                i++;
                if (i < len && src[i] == '\n') i++;
                row_done = true;
            } else if (src[i] == '\n') {
                i++;
                row_done = true;
            }
        }

        if (!csv_table_push(out, &tcap, row)) {
            fly_csv_free(out);
            return false;
        }
    }

    return true;
}

bool fly_csv_append_field(char **buf, size_t *len, size_t *cap,
                          const char *field, size_t field_len, char delim, bool leading_delim) {
    if (!buf || !len || !cap) return false;
    if (delim == '\0') delim = ',';
    if (!field) field_len = 0;

    if (leading_delim && !csv_buf_push(buf, len, cap, delim)) return false;

    bool needs_quote = false;
    for (size_t i = 0; i < field_len; i++) {
        char c = field[i];
        if (c == delim || c == '"' || c == '\n' || c == '\r') {
            needs_quote = true;
            break;
        }
    }

    if (!needs_quote) {
        if (!csv_buf_reserve(buf, cap, *len + field_len + 1)) return false;
        if (field_len > 0) memcpy(*buf + *len, field, field_len);
        *len += field_len;
        (*buf)[*len] = '\0';
        return true;
    }

    if (!csv_buf_push(buf, len, cap, '"')) return false;
    for (size_t i = 0; i < field_len; i++) {
        if (field[i] == '"') {
            if (!csv_buf_push(buf, len, cap, '"')) return false;
        }
        if (!csv_buf_push(buf, len, cap, field[i])) return false;
    }
    return csv_buf_push(buf, len, cap, '"');
}
