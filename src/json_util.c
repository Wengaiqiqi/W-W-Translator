#include "json_util.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static bool sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return true;
    size_t new_cap = sb->cap ? sb->cap * 2 : 128;
    while (new_cap < sb->len + extra + 1) {
        if (new_cap > (SIZE_MAX / 2)) return false;
        new_cap *= 2;
    }
    char *p = (char *)realloc(sb->data, new_cap);
    if (!p) return false;
    sb->data = p;
    sb->cap = new_cap;
    return true;
}

bool sb_append_n(StrBuf *sb, const char *s, size_t n) {
    if (!s && n > 0) return false;
    if (!sb_reserve(sb, n)) return false;
    if (n > 0) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

bool sb_append(StrBuf *sb, const char *s) {
    if (!s) return true;
    return sb_append_n(sb, s, strlen(s));
}

bool sb_append_char(StrBuf *sb, char c) {
    if (!sb_reserve(sb, 1)) return false;
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
    return true;
}

bool sb_append_json_escaped(StrBuf *sb, const char *raw_utf8) {
    if (!raw_utf8) return sb_append(sb, "");
    const unsigned char *p = (const unsigned char *)raw_utf8;
    while (*p) {
        unsigned char c = *p++;
        switch (c) {
            case '\"': if (!sb_append(sb, "\\\"")) return false; break;
            case '\\': if (!sb_append(sb, "\\\\")) return false; break;
            case '\b': if (!sb_append(sb, "\\b")) return false; break;
            case '\f': if (!sb_append(sb, "\\f")) return false; break;
            case '\n': if (!sb_append(sb, "\\n")) return false; break;
            case '\r': if (!sb_append(sb, "\\r")) return false; break;
            case '\t': if (!sb_append(sb, "\\t")) return false; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04X", (unsigned int)c);
                    if (!sb_append(sb, buf)) return false;
                } else {
                    if (!sb_append_char(sb, (char)c)) return false;
                }
                break;
        }
    }
    if (!sb->data) {
        return sb_append_n(sb, "", 0);
    }
    return true;
}

char *sb_detach(StrBuf *sb) {
    char *out = sb->data;
    if (!out) {
        out = (char *)calloc(1, 1);
    }
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    return out;
}

char *json_escape_string(const char *raw_utf8) {
    StrBuf sb;
    sb_init(&sb);
    if (!sb_append_json_escaped(&sb, raw_utf8)) {
        sb_free(&sb);
        return NULL;
    }
    return sb_detach(&sb);
}

/* ---- Recursive-descent JSON parser ---- */

typedef struct {
    const char *p;
} JsonCursor;

static void skip_ws(JsonCursor *c) {
    while (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') {
        c->p++;
    }
}

static JsonValue *alloc_val(JsonType t) {
    JsonValue *v = (JsonValue *)calloc(1, sizeof(JsonValue));
    if (v) v->type = t;
    return v;
}

static int hex_val(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static bool parse_hex4(JsonCursor *c, unsigned int *out) {
    unsigned int val = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_val(c->p[i]);
        if (h < 0) return false;
        val = (val << 4) | (unsigned int)h;
    }
    c->p += 4;
    *out = val;
    return true;
}

static bool append_utf8_cp(StrBuf *sb, unsigned int cp) {
    char buf[4];
    if (cp <= 0x7F) {
        buf[0] = (char)cp;
        return sb_append_n(sb, buf, 1);
    } else if (cp <= 0x7FF) {
        buf[0] = (char)(0xC0 | ((cp >> 6) & 0x1F));
        buf[1] = (char)(0x80 | (cp & 0x3F));
        return sb_append_n(sb, buf, 2);
    } else if (cp <= 0xFFFF) {
        buf[0] = (char)(0xE0 | ((cp >> 12) & 0x0F));
        buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = (char)(0x80 | (cp & 0x3F));
        return sb_append_n(sb, buf, 3);
    } else if (cp <= 0x10FFFF) {
        buf[0] = (char)(0xF0 | ((cp >> 18) & 0x07));
        buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = (char)(0x80 | (cp & 0x3F));
        return sb_append_n(sb, buf, 4);
    }
    return false;
}

static char *parse_string_raw(JsonCursor *c) {
    if (*c->p != '\"') return NULL;
    c->p++;
    StrBuf sb;
    sb_init(&sb);
    while (*c->p) {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '\"') {
            return sb_detach(&sb);
        }
        if (ch < 0x20) {
            sb_free(&sb);
            return NULL;
        }
        if (ch == '\\') {
            char esc = *c->p++;
            switch (esc) {
                case '\"': if (!sb_append_char(&sb, '\"')) goto fail; break;
                case '\\': if (!sb_append_char(&sb, '\\')) goto fail; break;
                case '/':  if (!sb_append_char(&sb, '/')) goto fail; break;
                case 'b':  if (!sb_append_char(&sb, '\b')) goto fail; break;
                case 'f':  if (!sb_append_char(&sb, '\f')) goto fail; break;
                case 'n':  if (!sb_append_char(&sb, '\n')) goto fail; break;
                case 'r':  if (!sb_append_char(&sb, '\r')) goto fail; break;
                case 't':  if (!sb_append_char(&sb, '\t')) goto fail; break;
                case 'u': {
                    unsigned int u1 = 0;
                    if (!parse_hex4(c, &u1)) goto fail;
                    if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                        if (c->p[0] == '\\' && c->p[1] == 'u') {
                            const char *save = c->p;
                            c->p += 2;
                            unsigned int u2 = 0;
                            if (parse_hex4(c, &u2) && u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                unsigned int cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                                if (!append_utf8_cp(&sb, cp)) goto fail;
                            } else {
                                c->p = save;
                                if (!append_utf8_cp(&sb, u1)) goto fail;
                            }
                        } else {
                            if (!append_utf8_cp(&sb, u1)) goto fail;
                        }
                    } else {
                        if (!append_utf8_cp(&sb, u1)) goto fail;
                    }
                    break;
                }
                default:
                    goto fail;
            }
        } else {
            if (!sb_append_char(&sb, (char)ch)) goto fail;
        }
    }
fail:
    sb_free(&sb);
    return NULL;
}

static JsonValue *parse_value(JsonCursor *c, int depth);

static JsonValue *parse_array(JsonCursor *c, int depth) {
    if (*c->p != '[') return NULL;
    c->p++;
    JsonValue *arr = alloc_val(JSON_ARRAY);
    if (!arr) return NULL;

    skip_ws(c);
    if (*c->p == ']') {
        c->p++;
        return arr;
    }

    for (;;) {
        skip_ws(c);
        JsonValue *item = parse_value(c, depth + 1);
        if (!item) {
            json_free(arr);
            return NULL;
        }
        if (arr->u.arr.count == arr->u.arr.cap) {
            size_t new_cap = arr->u.arr.cap ? arr->u.arr.cap * 2 : 8;
            JsonValue **items = (JsonValue **)realloc(arr->u.arr.items, new_cap * sizeof(JsonValue *));
            if (!items) {
                json_free(item);
                json_free(arr);
                return NULL;
            }
            arr->u.arr.items = items;
            arr->u.arr.cap = new_cap;
        }
        arr->u.arr.items[arr->u.arr.count++] = item;

        skip_ws(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == ']') {
            c->p++;
            return arr;
        }
        json_free(arr);
        return NULL;
    }
}

static JsonValue *parse_object(JsonCursor *c, int depth) {
    if (*c->p != '{') return NULL;
    c->p++;
    JsonValue *obj = alloc_val(JSON_OBJECT);
    if (!obj) return NULL;

    skip_ws(c);
    if (*c->p == '}') {
        c->p++;
        return obj;
    }

    for (;;) {
        skip_ws(c);
        char *key = parse_string_raw(c);
        if (!key) {
            json_free(obj);
            return NULL;
        }
        skip_ws(c);
        if (*c->p != ':') {
            free(key);
            json_free(obj);
            return NULL;
        }
        c->p++;
        skip_ws(c);
        JsonValue *val = parse_value(c, depth + 1);
        if (!val) {
            free(key);
            json_free(obj);
            return NULL;
        }
        if (obj->u.obj.count == obj->u.obj.cap) {
            size_t new_cap = obj->u.obj.cap ? obj->u.obj.cap * 2 : 8;
            char **keys = (char **)realloc(obj->u.obj.keys, new_cap * sizeof(char *));
            if (!keys) {
                free(key);
                json_free(val);
                json_free(obj);
                return NULL;
            }
            obj->u.obj.keys = keys;
            JsonValue **vals = (JsonValue **)realloc(obj->u.obj.vals, new_cap * sizeof(JsonValue *));
            if (!vals) {
                free(key);
                json_free(val);
                json_free(obj);
                return NULL;
            }
            obj->u.obj.vals = vals;
            obj->u.obj.cap = new_cap;
        }
        obj->u.obj.keys[obj->u.obj.count] = key;
        obj->u.obj.vals[obj->u.obj.count] = val;
        obj->u.obj.count++;

        skip_ws(c);
        if (*c->p == ',') {
            c->p++;
            continue;
        }
        if (*c->p == '}') {
            c->p++;
            return obj;
        }
        json_free(obj);
        return NULL;
    }
}

static JsonValue *parse_number(JsonCursor *c) {
    const char *start = c->p;
    if (*c->p == '-') c->p++;
    if (*c->p == '0') {
        c->p++;
    } else if (*c->p >= '1' && *c->p <= '9') {
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    } else {
        return NULL;
    }
    if (*c->p == '.') {
        c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return NULL;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }
    if (*c->p == 'e' || *c->p == 'E') {
        c->p++;
        if (*c->p == '+' || *c->p == '-') c->p++;
        if (!(*c->p >= '0' && *c->p <= '9')) return NULL;
        while (*c->p >= '0' && *c->p <= '9') c->p++;
    }

    char *endptr = NULL;
    double val = strtod(start, &endptr);
    if (endptr != c->p) return NULL;
    JsonValue *v = alloc_val(JSON_NUMBER);
    if (v) v->u.num_val = val;
    return v;
}

static JsonValue *parse_value(JsonCursor *c, int depth) {
    if (depth > 128) return NULL;
    skip_ws(c);
    char ch = *c->p;
    if (!ch) return NULL;

    if (ch == '\"') {
        char *s = parse_string_raw(c);
        if (!s) return NULL;
        JsonValue *v = alloc_val(JSON_STRING);
        if (!v) {
            free(s);
            return NULL;
        }
        v->u.str_val = s;
        return v;
    }
    if (ch == '{') return parse_object(c, depth);
    if (ch == '[') return parse_array(c, depth);
    if (strncmp(c->p, "true", 4) == 0) {
        c->p += 4;
        JsonValue *v = alloc_val(JSON_BOOL);
        if (v) v->u.bool_val = true;
        return v;
    }
    if (strncmp(c->p, "false", 5) == 0) {
        c->p += 5;
        JsonValue *v = alloc_val(JSON_BOOL);
        if (v) v->u.bool_val = false;
        return v;
    }
    if (strncmp(c->p, "null", 4) == 0) {
        c->p += 4;
        return alloc_val(JSON_NULL);
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        return parse_number(c);
    }
    return NULL;
}

JsonValue *json_parse(const char *src) {
    if (!src) return NULL;
    const unsigned char *u = (const unsigned char *)src;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) {
        src += 3;
    }
    JsonCursor c = { src };
    JsonValue *root = parse_value(&c, 0);
    if (!root) return NULL;
    skip_ws(&c);
    if (*c.p != '\0') {
        json_free(root);
        return NULL;
    }
    return root;
}

void json_free(JsonValue *v) {
    if (!v) return;
    switch (v->type) {
        case JSON_STRING:
            free(v->u.str_val);
            break;
        case JSON_ARRAY:
            for (size_t i = 0; i < v->u.arr.count; i++) {
                json_free(v->u.arr.items[i]);
            }
            free(v->u.arr.items);
            break;
        case JSON_OBJECT:
            for (size_t i = 0; i < v->u.obj.count; i++) {
                free(v->u.obj.keys[i]);
                json_free(v->u.obj.vals[i]);
            }
            free(v->u.obj.keys);
            free(v->u.obj.vals);
            break;
        default:
            break;
    }
    free(v);
}

const JsonValue *json_obj_get(const JsonValue *obj, const char *key) {
    if (!obj || obj->type != JSON_OBJECT || !key) return NULL;
    for (size_t i = 0; i < obj->u.obj.count; i++) {
        if (strcmp(obj->u.obj.keys[i], key) == 0) {
            return obj->u.obj.vals[i];
        }
    }
    return NULL;
}

const char *json_obj_get_str(const JsonValue *obj, const char *key, const char *def_val) {
    const JsonValue *v = json_obj_get(obj, key);
    if (v && v->type == JSON_STRING && v->u.str_val) {
        return v->u.str_val;
    }
    return def_val;
}

bool json_obj_get_bool(const JsonValue *obj, const char *key, bool def_val) {
    const JsonValue *v = json_obj_get(obj, key);
    if (v && v->type == JSON_BOOL) {
        return v->u.bool_val;
    }
    return def_val;
}

int json_obj_get_int(const JsonValue *obj, const char *key, int def_val) {
    const JsonValue *v = json_obj_get(obj, key);
    if (v && v->type == JSON_NUMBER) {
        return (int)llround(v->u.num_val);
    }
    return def_val;
}

size_t json_arr_len(const JsonValue *arr) {
    if (!arr || arr->type != JSON_ARRAY) return 0;
    return arr->u.arr.count;
}

const JsonValue *json_arr_get(const JsonValue *arr, size_t idx) {
    if (!arr || arr->type != JSON_ARRAY || idx >= arr->u.arr.count) return NULL;
    return arr->u.arr.items[idx];
}
