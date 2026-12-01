#include "llm_client.h"
#include "json_util.h"
#include <wchar.h>
#include <winhttp.h>

static bool ends_with_ci(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t flen = strlen(suffix);
    if (slen < flen) return false;
    return _stricmp(s + (slen - flen), suffix) == 0;
}

static void trim_ascii_inplace(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    size_t start = 0;
    while (start < len && (unsigned char)s[start] <= ' ') start++;
    size_t end = len;
    while (end > start && (unsigned char)s[end - 1] <= ' ') end--;
    if (start > 0 && end > start) {
        memmove(s, s + start, end - start);
    }
    s[end - start] = '\0';
}

static bool is_loopback_host_prefix(const char *s) {
    if (!s) return false;
    if (_strnicmp(s, "localhost", 9) == 0) {
        char c = s[9];
        return (c == '\0' || c == ':' || c == '/');
    }
    if (strncmp(s, "127.", 4) == 0) return true;
    if (strncmp(s, "[::1]", 5) == 0) return true;
    if (strncmp(s, "0.0.0.0", 7) == 0) {
        char c = s[7];
        return (c == '\0' || c == ':' || c == '/');
    }
    return false;
}

bool llm_build_endpoint_url(ProviderType provider, const char *base_url, char *out_url, size_t out_cap) {
    if (!out_url || out_cap == 0) return false;
    out_url[0] = '\0';

    char buf[512];
    if (!base_url || base_url[0] == '\0') {
        safe_strcpy(buf, sizeof(buf),
                    provider == PROVIDER_ANTHROPIC ? GT_DEFAULT_ANTHROPIC_BASE_URL : GT_DEFAULT_OPENAI_BASE_URL);
    } else {
        safe_strcpy(buf, sizeof(buf), base_url);
    }
    trim_ascii_inplace(buf);
    if (buf[0] == '\0') return false;

    char normalized[544];
    if (!strstr(buf, "://")) {
        const char *scheme = is_loopback_host_prefix(buf) ? "http" : "https";
        snprintf(normalized, sizeof(normalized), "%s://%s", scheme, buf);
    } else {
        safe_strcpy(normalized, sizeof(normalized), buf);
    }

    size_t nlen = strlen(normalized);
    while (nlen > 0 && normalized[nlen - 1] == '/') {
        normalized[--nlen] = '\0';
    }

    const char *scheme_end = strstr(normalized, "://");
    if (!scheme_end) return false;
    const char *host_start = scheme_end + 3;
    const char *path = strchr(host_start, '/');
    if (!path) path = "";

    if (provider == PROVIDER_OPENAI) {
        if (ends_with_ci(path, "/chat/completions")) {
            snprintf(out_url, out_cap, "%s", normalized);
        } else if (path[0] == '\0') {
            snprintf(out_url, out_cap, "%s/v1/chat/completions", normalized);
        } else {
            snprintf(out_url, out_cap, "%s/chat/completions", normalized);
        }
    } else {
        if (ends_with_ci(path, "/messages")) {
            snprintf(out_url, out_cap, "%s", normalized);
        } else if (ends_with_ci(path, "/v1")) {
            snprintf(out_url, out_cap, "%s/messages", normalized);
        } else {
            snprintf(out_url, out_cap, "%s/v1/messages", normalized);
        }
    }
    out_url[out_cap - 1] = '\0';
    return true;
}

static bool name_starts_with(const char *name, const char *prefix) {
    return _strnicmp(name, prefix, strlen(prefix)) == 0;
}

static bool api_host_is(const char *base_url, const char *domain) {
    const char *scheme = strstr(base_url, "://");
    const char *host = scheme ? scheme + 3 : base_url;
    size_t host_len = strcspn(host, "/:?#");
    size_t len = strlen(domain);
    return host_len >= len && _strnicmp(host + host_len - len, domain, len) == 0 &&
           (host_len == len || host[host_len - len - 1] == '.');
}

static const char *thinking_off_option(const AppConfig *cfg) {
    static const char none[] = ",\"reasoning_effort\":\"none\"";
    static const char disabled[] = ",\"thinking\":{\"type\":\"disabled\"}";
    const char *host = cfg->api_base_url;
    const char *last_slash = strrchr(cfg->model, '/');
    const char *model = last_slash ? last_slash + 1 : cfg->model;

    if (cfg->provider == PROVIDER_ANTHROPIC) {
        if (name_starts_with(model, "claude-sonnet-5-5") &&
            !api_host_is(host, "deepseek.com") && !api_host_is(host, "openrouter.ai")) {
            // This app sends no tools, so between_tools disables thinking for the whole request.
            return ",\"thinking\":{\"type\":\"between_tools\"}";
        }
        return disabled;
    }

    if (name_starts_with(model, "gpt-oss") || name_starts_with(model, "gemini-2.5-pro") ||
        name_starts_with(model, "gemini-3") || name_starts_with(model, "gemini-4") ||
        name_starts_with(model, "o1-") || name_starts_with(model, "o3-") ||
        name_starts_with(model, "o4-") || _stricmp(model, "o1") == 0 || _stricmp(model, "o3") == 0) {
        return NULL;
    }
    if (api_host_is(host, "openrouter.ai")) return ",\"reasoning\":{\"enabled\":false}";
    if (api_host_is(host, "aliyuncs.com") &&
        (name_starts_with(model, "qwen3") || name_starts_with(model, "deepseek") ||
         name_starts_with(model, "kimi-"))) return ",\"enable_thinking\":false";
    if (api_host_is(host, "deepseek.com") || name_starts_with(model, "deepseek-")) return disabled;

    if (name_starts_with(model, "gpt-4") || name_starts_with(model, "gpt-3") ||
        name_starts_with(model, "chatgpt-4") || name_starts_with(model, "gemini-2.0") ||
        name_starts_with(model, "qwen2") || name_starts_with(model, "qwen-plus") ||
        name_starts_with(model, "qwen-turbo") || name_starts_with(model, "qwen-max")) return "";
    if (name_starts_with(model, "qwen3") && !strstr(host, ":11434")) return ",\"enable_thinking\":false";
    if (api_host_is(host, "moonshot.cn") || api_host_is(host, "moonshot.ai")) {
        return name_starts_with(model, "kimi-k2") ? disabled : "";
    }
    return none;
}

static char *build_request_json(const AppConfig *cfg, const char *system_prompt,
                                const char *user_text, bool is_raw_test, const char *thinking) {
    if (!cfg || !user_text) return NULL;

    StrBuf user_content_sb;
    sb_init(&user_content_sb);
    if (is_raw_test) {
        sb_append(&user_content_sb, user_text);
    } else {
        sb_append(&user_content_sb, "<source_text>\n");
        sb_append(&user_content_sb, user_text);
        sb_append(&user_content_sb, "\n</source_text>");
    }
    char *wrapped_user = sb_detach(&user_content_sb);
    if (!wrapped_user) return NULL;

    StrBuf body;
    sb_init(&body);
    bool ok = true;

    const char *sys = (system_prompt && system_prompt[0]) ? system_prompt : "You are a helpful assistant.";

    if (cfg->provider == PROVIDER_OPENAI) {
        ok = ok && sb_append(&body, "{\"model\":\"");
        ok = ok && sb_append_json_escaped(&body, cfg->model);
        ok = ok && sb_append(&body, "\",\"messages\":[{\"role\":\"system\",\"content\":\"");
        ok = ok && sb_append_json_escaped(&body, sys);
        ok = ok && sb_append(&body, "\"},{\"role\":\"user\",\"content\":\"");
        ok = ok && sb_append_json_escaped(&body, wrapped_user);
        ok = ok && sb_append(&body, "\"}],\"stream\":false");
    } else {
        ok = ok && sb_append(&body, "{\"model\":\"");
        ok = ok && sb_append_json_escaped(&body, cfg->model);
        ok = ok && sb_append(&body, "\",\"max_tokens\":4096,\"system\":\"");
        ok = ok && sb_append_json_escaped(&body, sys);
        ok = ok && sb_append(&body, "\",\"messages\":[{\"role\":\"user\",\"content\":\"");
        ok = ok && sb_append_json_escaped(&body, wrapped_user);
        ok = ok && sb_append(&body, "\"}]");
    }
    ok = ok && sb_append(&body, thinking) && sb_append_char(&body, '}');

    free(wrapped_user);
    if (!ok) {
        sb_free(&body);
        return NULL;
    }
    return sb_detach(&body);
}

char *llm_build_request_json(const AppConfig *cfg, const char *system_prompt,
                             const char *user_text, bool is_raw_test) {
    if (!cfg) return NULL;
    const char *thinking = thinking_off_option(cfg);
    return thinking ? build_request_json(cfg, system_prompt, user_text, is_raw_test, thinking) : NULL;
}

static char *dup_trimmed_ws(const char *s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    size_t start = 0;
    while (start < len && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        start++;
    }
    size_t end = len;
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        end--;
    }
    char *out = (char *)malloc((end - start) + 1);
    if (!out) return NULL;
    if (end > start) memcpy(out, s + start, end - start);
    out[end - start] = '\0';
    return out;
}

static void set_err_fmt(char **out_err, const char *fmt, DWORD status_code, const char *detail) {
    if (!out_err) return;
    size_t cap = strlen(detail ? detail : "") + 128;
    char *msg = (char *)malloc(cap);
    if (!msg) return;
    snprintf(msg, cap, fmt, (unsigned int)status_code, detail ? detail : "");
    *out_err = msg;
}

bool llm_parse_response(ProviderType provider,
                        DWORD status_code,
                        const char *resp_body,
                        char **out_text,
                        char **out_err) {
    if (out_text) *out_text = NULL;
    if (out_err) *out_err = NULL;

    if (!resp_body || resp_body[0] == '\0') {
        set_err_fmt(out_err, "HTTP %u: 空响应体", status_code, "");
        return false;
    }

    JsonValue *root = json_parse(resp_body);
    if (!root || root->type != JSON_OBJECT) {
        json_free(root);
        char snippet[180];
        safe_strcpy(snippet, sizeof(snippet), resp_body);
        set_err_fmt(out_err, "HTTP %u: 无法解析响应 JSON (%s)", status_code, snippet);
        return false;
    }

    const JsonValue *err_val = json_obj_get(root, "error");
    if (err_val || status_code >= 400) {
        const char *err_msg = NULL;
        if (err_val && err_val->type == JSON_OBJECT) {
            err_msg = json_obj_get_str(err_val, "message", NULL);
            if (!err_msg) err_msg = json_obj_get_str(err_val, "type", NULL);
        } else if (err_val && err_val->type == JSON_STRING) {
            err_msg = err_val->u.str_val;
        }
        if (!err_msg) {
            err_msg = json_obj_get_str(root, "message", "API 请求失败");
        }
        set_err_fmt(out_err, "HTTP %u: %s", status_code, err_msg);
        json_free(root);
        return false;
    }

    StrBuf extracted;
    sb_init(&extracted);

    if (provider == PROVIDER_OPENAI) {
        const JsonValue *choices = json_obj_get(root, "choices");
        const JsonValue *c0 = json_arr_get(choices, 0);
        const JsonValue *msg = json_obj_get(c0, "message");
        const JsonValue *content = json_obj_get(msg, "content");
        if (content && content->type == JSON_STRING && content->u.str_val) {
            sb_append(&extracted, content->u.str_val);
        } else if (content && content->type == JSON_ARRAY) {
            size_t n = json_arr_len(content);
            for (size_t i = 0; i < n; i++) {
                const JsonValue *part = json_arr_get(content, i);
                const char *ptype = json_obj_get_str(part, "type", "");
                if (strcmp(ptype, "text") == 0) {
                    const char *t = json_obj_get_str(part, "text", NULL);
                    if (t) sb_append(&extracted, t);
                }
            }
        }
    } else {
        const JsonValue *content = json_obj_get(root, "content");
        if (content && content->type == JSON_ARRAY) {
            size_t n = json_arr_len(content);
            for (size_t i = 0; i < n; i++) {
                const JsonValue *block = json_arr_get(content, i);
                const char *btype = json_obj_get_str(block, "type", "");
                if (strcmp(btype, "thinking") == 0) continue;
                if (strcmp(btype, "text") == 0 || btype[0] == '\0') {
                    const char *t = json_obj_get_str(block, "text", NULL);
                    if (t) sb_append(&extracted, t);
                }
            }
        } else if (content && content->type == JSON_STRING && content->u.str_val) {
            sb_append(&extracted, content->u.str_val);
        }
    }

    json_free(root);

    char *raw = sb_detach(&extracted);
    char *trimmed = dup_trimmed_ws(raw);
    free(raw);

    if (!trimmed || trimmed[0] == '\0') {
        free(trimmed);
        if (out_err) *out_err = gt_strdup("模型返回内容为空");
        return false;
    }

    if (out_text) {
        *out_text = trimmed;
    } else {
        free(trimmed);
    }
    return true;
}

static char *format_winhttp_error(const char *prefix, DWORD err_code) {
    wchar_t *sys_msg = NULL;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    HMODULE hWinHttp = GetModuleHandleW(L"winhttp.dll");
    if (hWinHttp && err_code >= 12000 && err_code < 13000) {
        flags |= FORMAT_MESSAGE_FROM_HMODULE;
    }
    DWORD len = FormatMessageW(flags, hWinHttp, err_code, 0, (LPWSTR)&sys_msg, 0, NULL);
    char *utf8_sys = NULL;
    if (len > 0 && sys_msg) {
        while (len > 0 && (sys_msg[len - 1] == L'\r' || sys_msg[len - 1] == L'\n' || sys_msg[len - 1] == L' ')) {
            sys_msg[--len] = L'\0';
        }
        utf8_sys = wide_to_utf8_alloc(sys_msg);
    }
    if (sys_msg) LocalFree(sys_msg);

    size_t cap = strlen(prefix) + (utf8_sys ? strlen(utf8_sys) : 0) + 64;
    char *out = (char *)malloc(cap);
    if (out) {
        if (utf8_sys && utf8_sys[0]) {
            snprintf(out, cap, "%s (WinHTTP %lu: %s)", prefix, (unsigned long)err_code, utf8_sys);
        } else {
            snprintf(out, cap, "%s (错误码 %lu)", prefix, (unsigned long)err_code);
        }
    }
    free(utf8_sys);
    return out;
}

static char *llm_http_request(const AppConfig *cfg, const char *endpoint, const wchar_t *method,
                              const char *body, int receive_timeout, DWORD *status, char **out_err) {
    wchar_t *endpoint_w = utf8_to_wide_alloc(endpoint);
    if (!endpoint_w) {
        if (out_err) *out_err = gt_strdup("URL 编码转换失败");
        return NULL;
    }

    URL_COMPONENTSW uc = {0};
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = (DWORD)-1;
    uc.dwUrlPathLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(endpoint_w, 0, 0, &uc) || !uc.dwHostNameLength ||
        (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP)) {
        free(endpoint_w);
        if (out_err) *out_err = gt_strdup("无法解析 API URL，请检查 http:// 或 https:// 地址");
        return NULL;
    }

    size_t host_len = uc.dwHostNameLength;
    size_t path_len = uc.dwUrlPathLength;
    size_t extra_len = uc.dwExtraInfoLength;
    wchar_t *host = malloc((host_len + 1) * sizeof(*host));
    wchar_t *path = malloc((path_len + extra_len + 2) * sizeof(*path));
    if (!host || !path) {
        free(host);
        free(path);
        free(endpoint_w);
        if (out_err) *out_err = gt_strdup("内存分配失败");
        return NULL;
    }
    wmemcpy(host, uc.lpszHostName, host_len);
    host[host_len] = L'\0';
    if (path_len) {
        wmemcpy(path, uc.lpszUrlPath, path_len);
    } else {
        path[path_len++] = L'/';
    }
    if (extra_len) wmemcpy(path + path_len, uc.lpszExtraInfo, extra_len);
    path[path_len + extra_len] = L'\0';
    free(endpoint_w);

    const wchar_t *agent = L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) GlobalTranscriber/1.0";
    HINTERNET session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    HINTERNET connection = NULL, request = NULL;
    StrBuf headers, response;
    sb_init(&headers);
    sb_init(&response);
    wchar_t *headers_w = NULL;
    char *result = NULL;
    const char *http_error = "WinHTTP 初始化失败";
    DWORD error = 0;
    if (!session) goto http_failed;
    WinHttpSetTimeouts(session, 5000, 8000, 10000, receive_timeout);

    http_error = "连接服务器失败";
    connection = WinHttpConnect(session, host, uc.nPort, 0);
    if (!connection) goto http_failed;

    http_error = "创建 HTTP 请求失败";
    DWORD flags = uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    request = WinHttpOpenRequest(connection, method, path, NULL,
                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) goto http_failed;

    bool header_ok = sb_append(&headers, "Accept: application/json\r\n");
    if (body) header_ok = header_ok && sb_append(&headers, "Content-Type: application/json\r\n");
    if (cfg->provider == PROVIDER_ANTHROPIC) {
        header_ok = header_ok && sb_append(&headers, "anthropic-version: 2023-06-01\r\n");
    }
    if (cfg->api_key[0]) {
        const char *prefix = cfg->provider == PROVIDER_OPENAI ? "Authorization: Bearer " : "x-api-key: ";
        header_ok = header_ok && sb_append(&headers, prefix) && sb_append(&headers, cfg->api_key) &&
                    sb_append(&headers, "\r\n");
    }
    if (header_ok) headers_w = utf8_to_wide_alloc(headers.data);
    if (!headers_w) {
        if (out_err) *out_err = gt_strdup("构造 HTTP 请求头失败");
        goto done;
    }

    DWORD body_len = body ? (DWORD)strlen(body) : 0;
    http_error = "发送请求失败";
    if (!WinHttpSendRequest(request, headers_w, (DWORD)-1L, (void *)body, body_len, body_len, 0)) goto http_failed;
    http_error = "等待响应超时或失败";
    if (!WinHttpReceiveResponse(request, NULL)) goto http_failed;

    DWORD status_size = sizeof(*status);
    http_error = "读取 HTTP 状态失败";
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, status, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) goto http_failed;

    http_error = "读取响应失败";
    char chunk[8192];
    for (;;) {
        DWORD bytes = 0;
        if (!WinHttpReadData(request, chunk, sizeof(chunk), &bytes)) goto http_failed;
        if (!bytes) break;
        if (response.len + bytes > 8 * 1024 * 1024) {
            if (out_err) *out_err = gt_strdup("响应体超过 8 MB 限制");
            goto done;
        }
        if (!sb_append_n(&response, chunk, bytes)) {
            if (out_err) *out_err = gt_strdup("内存不足");
            goto done;
        }
    }
    result = sb_detach(&response);
    goto done;

http_failed:
    error = GetLastError();
    if (out_err) *out_err = format_winhttp_error(http_error, error);
done:
    free(headers_w);
    sb_free(&headers);
    sb_free(&response);
    free(host);
    free(path);
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (session) WinHttpCloseHandle(session);
    return result;
}

bool llm_request_sync(const AppConfig *cfg,
                      const char *system_prompt,
                      const char *user_text,
                      bool is_raw_test,
                      char **out_text,
                      char **out_err) {
    if (out_text) *out_text = NULL;
    if (out_err) *out_err = NULL;
    if (!cfg || !user_text) {
        if (out_err) *out_err = gt_strdup("内部参数无效");
        return false;
    }

    char endpoint[640];
    if (!llm_build_endpoint_url(cfg->provider, cfg->api_base_url, endpoint, sizeof(endpoint))) {
        if (out_err) *out_err = gt_strdup("API Base URL 格式无效");
        return false;
    }
    const char *thinking = thinking_off_option(cfg);
    if (!thinking) {
        if (out_err) *out_err = gt_strdup("此模型无法关闭思考，请选择支持关闭思考的模型。");
        return false;
    }
    char *body = build_request_json(cfg, system_prompt, user_text, is_raw_test, thinking);
    if (!body) {
        if (out_err) *out_err = gt_strdup("构造请求 JSON 失败");
        return false;
    }

    DWORD status = 0;
    char *response = llm_http_request(cfg, endpoint, L"POST", body, 45000, &status, out_err);
    free(body);
    if (!response) return false;
    bool ok = llm_parse_response(cfg->provider, status, response, out_text, out_err);
    free(response);
    return ok;
}

void llm_model_list_free(LlmModelList *models) {
    for (size_t i = 0; i < models->count; i++) free(models->ids[i]);
    free(models->ids);
    *models = (LlmModelList){0};
}

static int compare_model_ids(const void *left, const void *right) {
    return strcmp(*(char *const *)left, *(char *const *)right);
}

static bool append_model_page(LlmModelList *models, const JsonValue *data) {
    size_t count = json_arr_len(data);
    if (!count) return true;
    char **ids = realloc(models->ids, (models->count + count) * sizeof(*ids));
    if (!ids) return false;
    models->ids = ids;
    for (size_t i = 0; i < count; i++) {
        const char *id = json_obj_get_str(json_arr_get(data, i), "id", "");
        size_t length = strlen(id);
        if (!length || length >= sizeof(((AppConfig *)0)->model)) continue;
        char *item = gt_strdup(id);
        if (!item) return false;
        models->ids[models->count++] = item;
    }
    return true;
}

static char *model_page_url(const char *endpoint, const char *cursor) {
    if (!cursor) return gt_strdup(endpoint);
    StrBuf url;
    sb_init(&url);
    bool ok = sb_append(&url, endpoint) && sb_append(&url, "?after_id=");
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)cursor; ok && *p; p++) {
        unsigned char ch = *p;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            ok = sb_append_char(&url, (char)ch);
        } else {
            char encoded[3] = { '%', hex[ch >> 4], hex[ch & 15] };
            ok = sb_append_n(&url, encoded, sizeof(encoded));
        }
    }
    if (ok) return sb_detach(&url);
    sb_free(&url);
    return NULL;
}

bool llm_list_models(const AppConfig *cfg, LlmModelList *models, char **out_err) {
    *models = (LlmModelList){0};
    if (out_err) *out_err = NULL;
    const char *error = "获取模型失败";
    char endpoint[640];
    const char *suffix = cfg->provider == PROVIDER_ANTHROPIC ? "/messages" : "/chat/completions";
    if (!llm_build_endpoint_url(cfg->provider, cfg->api_base_url, endpoint, sizeof(endpoint)) ||
        !ends_with_ci(endpoint, suffix)) {
        if (out_err) *out_err = gt_strdup("API Base URL 格式无效");
        return false;
    }
    strcpy(endpoint + strlen(endpoint) - strlen(suffix), "/models");

    char *cursor = NULL;
    bool complete = false;
    for (int page = 0; page < 32; page++) {
        char *url = model_page_url(endpoint, cursor);
        if (!url) {
            error = "内存不足";
            break;
        }
        DWORD status = 0;
        char *response = llm_http_request(cfg, url, L"GET", NULL, 12000, &status, out_err);
        free(url);
        if (!response) break;
        if (status < 200 || status >= 300) {
            set_err_fmt(out_err, "HTTP %u：获取模型失败（%s）", status, "请检查接口地址和 API Key");
            free(response);
            break;
        }

        JsonValue *root = json_parse(response);
        free(response);
        const JsonValue *data = json_obj_get(root, "data");
        if (!data || data->type != JSON_ARRAY) {
            json_free(root);
            error = "接口未返回模型列表";
            break;
        }
        if (!append_model_page(models, data)) {
            json_free(root);
            error = "内存不足";
            break;
        }
        if (cfg->provider != PROVIDER_ANTHROPIC || !json_obj_get_bool(root, "has_more", false)) {
            json_free(root);
            complete = true;
            break;
        }
        const char *last = json_obj_get_str(root, "last_id", "");
        bool valid_cursor = last[0] && (!cursor || strcmp(last, cursor) != 0);
        char *next = valid_cursor ? gt_strdup(last) : NULL;
        json_free(root);
        free(cursor);
        cursor = next;
        error = "接口未返回完整的模型列表";
        if (!cursor) break;
    }
    free(cursor);
    if (!complete) {
        if (out_err && !*out_err) *out_err = gt_strdup(error);
        llm_model_list_free(models);
        return false;
    }

    if (models->count > 1) {
        qsort(models->ids, models->count, sizeof(*models->ids), compare_model_ids);
        size_t unique = 1;
        for (size_t i = 1; i < models->count; i++) {
            if (strcmp(models->ids[i], models->ids[unique - 1]) == 0) {
                free(models->ids[i]);
            } else {
                models->ids[unique++] = models->ids[i];
            }
        }
        models->count = unique;
    }
    return true;
}
