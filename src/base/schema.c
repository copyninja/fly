#include "fly/schema.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *json_kind_name(const fly_json_t *v) {
    if (v == nullptr) return "null";
    switch (v->kind) {
        case FLY_JSON_NULL:   return "null";
        case FLY_JSON_BOOL:   return "boolean";
        case FLY_JSON_NUMBER: return "number";
        case FLY_JSON_STRING: return "string";
        case FLY_JSON_ARRAY:  return "array";
        case FLY_JSON_OBJECT: return "object";
    }
    return "unknown";
}

static bool is_integer_value(const fly_json_t *v) {
    if (v == nullptr || v->kind != FLY_JSON_NUMBER) return false;
    double ip = 0.0;
    return isfinite(v->as.number) && modf(v->as.number, &ip) == 0.0;
}

static bool schema_has_type(const fly_json_t *schema, const char *type_name) {
    const fly_json_t *t = fly_json_obj_get(schema, "type");
    if (t == nullptr) return false;
    if (t->kind == FLY_JSON_STRING) {
        return strcmp(t->as.string.ptr, type_name) == 0;
    }
    if (t->kind == FLY_JSON_ARRAY) {
        for (size_t i = 0; i < t->as.array.len; ++i) {
            const fly_json_t *el = t->as.array.items[i];
            if (el->kind == FLY_JSON_STRING && strcmp(el->as.string.ptr, type_name) == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool matches_type_name(const fly_json_t *val, const char *type_name) {
    if (strcmp(type_name, "null") == 0)    return val == nullptr || val->kind == FLY_JSON_NULL;
    if (strcmp(type_name, "boolean") == 0) return val != nullptr && val->kind == FLY_JSON_BOOL;
    if (strcmp(type_name, "number") == 0)  return val != nullptr && val->kind == FLY_JSON_NUMBER;
    if (strcmp(type_name, "integer") == 0) return is_integer_value(val);
    if (strcmp(type_name, "string") == 0)  return val != nullptr && val->kind == FLY_JSON_STRING;
    if (strcmp(type_name, "array") == 0)   return val != nullptr && val->kind == FLY_JSON_ARRAY;
    if (strcmp(type_name, "object") == 0)  return val != nullptr && val->kind == FLY_JSON_OBJECT;
    return true;
}

static bool is_required_prop(const fly_json_t *schema, const char *key) {
    const fly_json_t *req = fly_json_obj_get(schema, "required");
    if (req == nullptr || req->kind != FLY_JSON_ARRAY) {
        return false;
    }
    for (size_t i = 0; i < req->as.array.len; ++i) {
        const fly_json_t *el = req->as.array.items[i];
        if (el != nullptr && el->kind == FLY_JSON_STRING && strcmp(el->as.string.ptr, key) == 0) {
            return true;
        }
    }
    return false;
}

static void append_err(fly_buf_t *err, const char *path, const char *msg) {
    if (err == nullptr) return;
    if (err->len > 0) {
        (void)fly_buf_append_ch(err, '\n');
    }
    const char *label = (path != nullptr && path[0] != '\0') ? path : "<root>";
    (void)fly_buf_append_fmt(err, "- %s: %s", label, msg);
}

static bool try_parse_strict_number(const char *s, size_t len, double *out) {
    if (len == 0) return false;
    /* Trim surrounding ASCII whitespace. */
    while (len > 0 && (s[0] == ' ' || s[0] == '\t')) { ++s; --len; }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t')) { --len; }
    if (len == 0) return false;

    char tmp[64];
    char *buf = len < sizeof(tmp) ? tmp : malloc(len + 1);
    if (buf == nullptr) return false;
    memcpy(buf, s, len);
    buf[len] = '\0';

    errno = 0;
    char *end = nullptr;
    double v = strtod(buf, &end);
    bool ok = (end == buf + len && isfinite(v) && errno != ERANGE);
    if (buf != tmp) free(buf);
    if (ok) *out = v;
    return ok;
}

static bool validate_node(
    fly_arena_t       *arena,
    const fly_json_t  *schema,
    fly_json_t       **io_val,
    const char        *path,
    fly_buf_t         *err,
    bool               coerce
) {
    if (schema == nullptr || schema->kind != FLY_JSON_OBJECT) {
        return true;
    }

    fly_json_t *val = *io_val;

    /* Loose Pi-compatible coercion before type checking. */
    if (coerce && val != nullptr) {
        if ((schema_has_type(schema, "number") || schema_has_type(schema, "integer")) &&
            val->kind == FLY_JSON_STRING) {
            double num = 0.0;
            if (try_parse_strict_number(val->as.string.ptr, val->as.string.len, &num)) {
                if (!schema_has_type(schema, "integer") || floor(num) == num) {
                    fly_json_t *n = fly_json_new_number(arena, num);
                    if (n != nullptr) {
                        val = n;
                        *io_val = n;
                    }
                }
            }
        } else if (schema_has_type(schema, "boolean") && val->kind == FLY_JSON_STRING) {
            if (strcmp(val->as.string.ptr, "true") == 0) {
                fly_json_t *b = fly_json_new_bool(arena, true);
                if (b != nullptr) { val = b; *io_val = b; }
            } else if (strcmp(val->as.string.ptr, "false") == 0) {
                fly_json_t *b = fly_json_new_bool(arena, false);
                if (b != nullptr) { val = b; *io_val = b; }
            }
        } else if (schema_has_type(schema, "array") && val->kind != FLY_JSON_ARRAY && val->kind != FLY_JSON_NULL) {
            fly_json_t *arr = fly_json_new_array(arena);
            if (arr != nullptr && fly_json_arr_push(arena, arr, val) == FLY_OK) {
                val = arr;
                *io_val = arr;
            }
        }
    }

    /* const */
    const fly_json_t *cval = fly_json_obj_get(schema, "const");
    if (cval != nullptr && !fly_json_equal(val, cval)) {
        append_err(err, path, "does not match const value");
        return false;
    }

    /* enum */
    const fly_json_t *eval = fly_json_obj_get(schema, "enum");
    if (eval != nullptr && eval->kind == FLY_JSON_ARRAY) {
        bool found = false;
        for (size_t i = 0; i < eval->as.array.len; ++i) {
            if (fly_json_equal(val, eval->as.array.items[i])) {
                found = true;
                break;
            }
        }
        if (!found) {
            append_err(err, path, "value not in enum");
            return false;
        }
    }

    /* anyOf */
    const fly_json_t *any_of = fly_json_obj_get(schema, "anyOf");
    if (any_of != nullptr && any_of->kind == FLY_JSON_ARRAY) {
        bool matched = false;
        for (size_t i = 0; i < any_of->as.array.len; ++i) {
            fly_json_t *copy = fly_json_clone(arena, val);
            if (validate_node(arena, any_of->as.array.items[i], &copy, path, nullptr, coerce)) {
                *io_val = copy;
                matched = true;
                break;
            }
        }
        if (!matched) {
            append_err(err, path, "does not match anyOf schema");
            return false;
        }
    }

    /* oneOf */
    const fly_json_t *one_of = fly_json_obj_get(schema, "oneOf");
    if (one_of != nullptr && one_of->kind == FLY_JSON_ARRAY) {
        size_t matches = 0;
        fly_json_t *matched_val = val;
        for (size_t i = 0; i < one_of->as.array.len; ++i) {
            fly_json_t *copy = fly_json_clone(arena, val);
            if (validate_node(arena, one_of->as.array.items[i], &copy, path, nullptr, coerce)) {
                ++matches;
                matched_val = copy;
            }
        }
        if (matches != 1) {
            append_err(err, path, "does not match exactly one oneOf schema");
            return false;
        }
        *io_val = matched_val;
        val = matched_val;
    }

    /* type */
    const fly_json_t *type_node = fly_json_obj_get(schema, "type");
    if (type_node != nullptr) {
        bool ok = false;
        if (type_node->kind == FLY_JSON_STRING) {
            ok = matches_type_name(val, type_node->as.string.ptr);
            if (!ok) {
                char msg[96];
                snprintf(msg, sizeof(msg), "expected %s, got %s", type_node->as.string.ptr, json_kind_name(val));
                append_err(err, path, msg);
                return false;
            }
        } else if (type_node->kind == FLY_JSON_ARRAY) {
            for (size_t i = 0; i < type_node->as.array.len; ++i) {
                const fly_json_t *el = type_node->as.array.items[i];
                if (el->kind == FLY_JSON_STRING && matches_type_name(val, el->as.string.ptr)) {
                    ok = true;
                    break;
                }
            }
            if (!ok) {
                char msg[96];
                snprintf(msg, sizeof(msg), "unexpected type %s", json_kind_name(val));
                append_err(err, path, msg);
                return false;
            }
        }
    }

    if (val == nullptr) {
        return true;
    }

    bool valid = true;

    /* numeric constraints */
    if (val->kind == FLY_JSON_NUMBER) {
        const fly_json_t *min_n = fly_json_obj_get(schema, "minimum");
        if (min_n != nullptr && min_n->kind == FLY_JSON_NUMBER && val->as.number < min_n->as.number) {
            append_err(err, path, "value below minimum");
            valid = false;
        }
        const fly_json_t *max_n = fly_json_obj_get(schema, "maximum");
        if (max_n != nullptr && max_n->kind == FLY_JSON_NUMBER && val->as.number > max_n->as.number) {
            append_err(err, path, "value exceeds maximum");
            valid = false;
        }
    }

    /* string constraints */
    if (val->kind == FLY_JSON_STRING) {
        const fly_json_t *min_l = fly_json_obj_get(schema, "minLength");
        if (min_l != nullptr && min_l->kind == FLY_JSON_NUMBER && (double)val->as.string.len < min_l->as.number) {
            append_err(err, path, "string shorter than minLength");
            valid = false;
        }
        const fly_json_t *max_l = fly_json_obj_get(schema, "maxLength");
        if (max_l != nullptr && max_l->kind == FLY_JSON_NUMBER && (double)val->as.string.len > max_l->as.number) {
            append_err(err, path, "string longer than maxLength");
            valid = false;
        }
    }

    /* array items */
    if (val->kind == FLY_JSON_ARRAY) {
        const fly_json_t *items_schema = fly_json_obj_get(schema, "items");
        if (items_schema != nullptr && items_schema->kind == FLY_JSON_OBJECT) {
            for (size_t i = 0; i < val->as.array.len; ++i) {
                fly_buf_t child_path;
                fly_buf_init(&child_path);
                (void)fly_buf_append_fmt(&child_path, "%s[%zu]", path != nullptr ? path : "", i);
                if (!validate_node(arena, items_schema, &val->as.array.items[i], child_path.data, err, coerce)) {
                    valid = false;
                }
                fly_buf_free(&child_path);
            }
        }
    }

    /* object properties, required, additionalProperties */
    if (val->kind == FLY_JSON_OBJECT) {
        /* Drop null values on optional properties during coercion. */
        if (coerce) {
            for (size_t i = 0; i < val->as.object.len; ) {
                fly_json_kv_t *kv = &val->as.object.items[i];
                if (kv->val != nullptr && kv->val->kind == FLY_JSON_NULL && !is_required_prop(schema, kv->key)) {
                    fly_json_obj_del(val, kv->key);
                    continue;
                }
                ++i;
            }
        }

        const fly_json_t *req = fly_json_obj_get(schema, "required");
        if (req != nullptr && req->kind == FLY_JSON_ARRAY) {
            for (size_t i = 0; i < req->as.array.len; ++i) {
                const fly_json_t *rkey = req->as.array.items[i];
                if (rkey == nullptr || rkey->kind != FLY_JSON_STRING) continue;
                if (fly_json_obj_get(val, rkey->as.string.ptr) == nullptr) {
                    fly_buf_t child_path;
                    fly_buf_init(&child_path);
                    if (path != nullptr && path[0] != '\0') {
                        (void)fly_buf_append_fmt(&child_path, "%s.%s", path, rkey->as.string.ptr);
                    } else {
                        (void)fly_buf_append_cstr(&child_path, rkey->as.string.ptr);
                    }
                    append_err(err, child_path.data, "missing");
                    fly_buf_free(&child_path);
                    valid = false;
                }
            }
        }

        const fly_json_t *props = fly_json_obj_get(schema, "properties");
        const fly_json_t *addl = fly_json_obj_get(schema, "additionalProperties");

        for (size_t i = 0; i < val->as.object.len; ++i) {
            fly_json_kv_t *kv = &val->as.object.items[i];
            fly_json_t *prop_schema = props != nullptr ? fly_json_obj_get(props, kv->key) : nullptr;
            fly_buf_t child_path;
            fly_buf_init(&child_path);
            if (path != nullptr && path[0] != '\0') {
                (void)fly_buf_append_fmt(&child_path, "%s.%s", path, kv->key);
            } else {
                (void)fly_buf_append_cstr(&child_path, kv->key);
            }
            if (prop_schema != nullptr) {
                if (!validate_node(arena, prop_schema, &kv->val, child_path.data, err, coerce)) {
                    valid = false;
                }
            } else if (addl != nullptr) {
                if (addl->kind == FLY_JSON_BOOL && !addl->as.boolean) {
                    append_err(err, child_path.data, "additional property not allowed");
                    valid = false;
                } else if (addl->kind == FLY_JSON_OBJECT) {
                    if (!validate_node(arena, addl, &kv->val, child_path.data, err, coerce)) {
                        valid = false;
                    }
                }
            }
            fly_buf_free(&child_path);
        }
    }

    return valid;
}

fly_status_t fly_schema_validate_and_coerce(
    fly_arena_t       *arena,
    const fly_json_t  *schema,
    fly_json_t       **io_value,
    fly_buf_t         *err_out
) {
    if (arena == nullptr || io_value == nullptr) {
        return FLY_ERR_INVALID_ARG;
    }
    if (schema == nullptr) {
        return FLY_OK;
    }
    bool ok = validate_node(arena, schema, io_value, "", err_out, true);
    return ok ? FLY_OK : FLY_ERR_VALIDATION;
}
