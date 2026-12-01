#ifndef GT_JSON_UTIL_H
#define GT_JSON_UTIL_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    JSON_NULL = 0,
    JSON_BOOL,
    JSON_NUMBER,
    JSON_STRING,
    JSON_ARRAY,
    JSON_OBJECT
} JsonType;

typedef struct JsonValue {
    JsonType type;
    union {
        bool   bool_val;
        double num_val;
        char  *str_val;
        struct {
            struct JsonValue **items;
            size_t count;
            size_t cap;
        } arr;
        struct {
            char **keys;
            struct JsonValue **vals;
            size_t count;
            size_t cap;
        } obj;
    } u;
} JsonValue;

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} StrBuf;

void sb_init(StrBuf *sb);
void sb_free(StrBuf *sb);
bool sb_append_n(StrBuf *sb, const char *s, size_t n);
bool sb_append(StrBuf *sb, const char *s);
bool sb_append_char(StrBuf *sb, char c);
bool sb_append_json_escaped(StrBuf *sb, const char *raw_utf8);
char *sb_detach(StrBuf *sb);

JsonValue *json_parse(const char *src);
void json_free(JsonValue *v);

const JsonValue *json_obj_get(const JsonValue *obj, const char *key);
const char *json_obj_get_str(const JsonValue *obj, const char *key, const char *def_val);
bool json_obj_get_bool(const JsonValue *obj, const char *key, bool def_val);
int json_obj_get_int(const JsonValue *obj, const char *key, int def_val);
size_t json_arr_len(const JsonValue *arr);
const JsonValue *json_arr_get(const JsonValue *arr, size_t idx);

char *json_escape_string(const char *raw_utf8);

#endif /* GT_JSON_UTIL_H */
