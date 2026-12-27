#include "fly/base.h"

const char *fly_status_str(fly_status_t status) {
    switch (status) {
        case FLY_OK:                 return "ok";
        case FLY_ERR_INVALID_ARG:    return "invalid argument";
        case FLY_ERR_NOT_FOUND:      return "not found";
        case FLY_ERR_ALREADY_EXISTS: return "already exists";
        case FLY_ERR_ABI_MISMATCH:   return "abi mismatch";
        case FLY_ERR_IO:             return "i/o error";
        case FLY_ERR_NO_MEMORY:      return "out of memory";
        case FLY_ERR_UNSUPPORTED:    return "unsupported";
        case FLY_ERR_ABORTED:        return "aborted";
        case FLY_ERR_PARSE:          return "parse error";
        case FLY_ERR_VALIDATION:     return "validation error";
        case FLY_ERR_INTERNAL:       return "internal error";
    }
    return "unknown error";
}
