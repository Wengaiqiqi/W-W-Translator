#include "../src/common.h"
#include "../src/json_util.h"
#include "../src/config.h"
#include "../src/llm_client.h"
#include "../src/clipboard_input.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define ASSERT_TRUE(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
        g_fail++; \
    } else { \
        g_pass++; \
    } \
} while (0)

#define ASSERT_STR_EQ(a, b, msg) do { \
    const char *_a = (a); \
    const char *_b = (b); \
    if (!_a || !_b || strcmp(_a, _b) != 0) { \
        fprintf(stderr, "[FAIL] %s:%d: %s (got=\"%s\", expected=\"%s\")\n", \
                __FILE__, __LINE__, (msg), _a ? _a : "(null)", _b ? _b : "(null)"); \
        g_fail++; \
    } else { \
        g_pass++; \
    } \
} while (0)

static void test_json_parser_and_escaper(void) {
    const char *sample =
        "{\"ok\":true,\"count\":42,\"neg\":-3.5,\"nil\":null,"
        "\"zh\":\"\xE4\xBD\xA0\xE5\xA5\xBD\\n\\\"\xE4\xB8\x96\xE7\x95\x8C\\\"\","
        "\"uni\":\"\\u4E2D\\u6587\\uD83D\\uDE80\","
        "\"arr\":[1,\"two\",{\"inner\":\"v\"}]}";

    JsonValue *root = json_parse(sample);
    ASSERT_TRUE(root != NULL && root->type == JSON_OBJECT, "parse valid complex JSON");
    if (root) {
        ASSERT_TRUE(json_obj_get_bool(root, "ok", false) == true, "json bool true");
        ASSERT_TRUE(json_obj_get_int(root, "count", 0) == 42, "json int 42");
        ASSERT_TRUE(json_obj_get(root, "nil")->type == JSON_NULL, "json null");
        ASSERT_STR_EQ(json_obj_get_str(root, "zh", ""), "\xE4\xBD\xA0\xE5\xA5\xBD\n\"\xE4\xB8\x96\xE7\x95\x8C\"", "json UTF-8 + escapes");
        ASSERT_STR_EQ(json_obj_get_str(root, "uni", ""), "\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x9A\x80", "json \\uXXXX + surrogate pair");
        const JsonValue *arr = json_obj_get(root, "arr");
        ASSERT_TRUE(json_arr_len(arr) == 3, "json array len 3");
        ASSERT_STR_EQ(json_obj_get_str(json_arr_get(arr, 2), "inner", ""), "v", "nested object in array");
        json_free(root);
    }

    ASSERT_TRUE(json_parse("{\"a\":") == NULL, "reject truncated JSON");
    ASSERT_TRUE(json_parse("{\"a\":1} trailing") == NULL, "reject trailing garbage");

    const char *raw = "line1\n\"quoted\"\t\\slash\\ \xE6\xB5\x8B\xE8\xAF\x95";
    char *esc = json_escape_string(raw);
    ASSERT_TRUE(esc != NULL, "json_escape_string non-null");
    if (esc) {
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, "{\"text\":\"");
        sb_append(&sb, esc);
        sb_append(&sb, "\"}");
        char *doc = sb_detach(&sb);
        JsonValue *rt = json_parse(doc);
        ASSERT_TRUE(rt != NULL, "escaped JSON round-trip parses");
        if (rt) {
            ASSERT_STR_EQ(json_obj_get_str(rt, "text", ""), raw, "round-trip string matches original");
            json_free(rt);
        }
        free(doc);
        free(esc);
    }
}

static void test_startup_registration(void) {
    static const wchar_t run_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    wchar_t fixture[80];
    swprintf_s(fixture, ARRAYSIZE(fixture), L"Software\\WWTranslateStartupTest-%lu", GetCurrentProcessId());
    HKEY root;
    LSTATUS created = RegCreateKeyExW(HKEY_CURRENT_USER, fixture, 0, NULL, REG_OPTION_NON_VOLATILE,
                                     KEY_ALL_ACCESS, NULL, &root, NULL);
    ASSERT_TRUE(created == ERROR_SUCCESS, "create isolated startup test registry");
    if (created != ERROR_SUCCESS) return;
    LSTATUS redirected = RegOverridePredefKey(HKEY_CURRENT_USER, root);
    ASSERT_TRUE(redirected == ERROR_SUCCESS, "redirect HKCU in the test process");
    if (redirected == ERROR_SUCCESS) {
        ASSERT_TRUE(!config_startup_enabled(), "startup defaults to disabled");
        ASSERT_TRUE(config_set_startup_enabled(true), "enable startup");
        ASSERT_TRUE(config_startup_enabled(), "read enabled startup");

        wchar_t command[261], exe[MAX_PATH], expected[261];
        GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
        _snwprintf_s(expected, ARRAYSIZE(expected), _TRUNCATE, L"\"%ls\" --silent", exe);
        DWORD bytes = sizeof(command);
        ASSERT_TRUE(RegGetValueW(HKEY_CURRENT_USER, run_key, GT_APP_NAME_W, RRF_RT_REG_SZ,
                                 NULL, command, &bytes) == ERROR_SUCCESS &&
                    wcscmp(command, expected) == 0, "register the quoted executable for silent startup");
        ASSERT_TRUE(config_set_startup_enabled(false) && !config_startup_enabled(), "remove the startup entry");
        ASSERT_TRUE(config_set_startup_enabled(false), "disable startup when its entry is already absent");
        ASSERT_TRUE(RegOverridePredefKey(HKEY_CURRENT_USER, NULL) == ERROR_SUCCESS, "restore HKCU mapping");
    }
    RegCloseKey(root);
    RegDeleteTreeW(HKEY_CURRENT_USER, fixture);
}

static void test_config_persistence(void) {
    wchar_t tmp_dir[MAX_PATH] = {0};
    wchar_t cfg_path[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmp_dir);
    _snwprintf(cfg_path, MAX_PATH, L"%sgt_test_config_%lu.json", tmp_dir, (unsigned long)GetCurrentProcessId());
    DeleteFileW(cfg_path);

    ASSERT_TRUE(config_init_path(cfg_path), "config_init_path creates default config");

    AppConfig cfg;
    config_get_snapshot(&cfg);
    ASSERT_TRUE(cfg.provider == PROVIDER_OPENAI, "default provider openai");
    ASSERT_TRUE(cfg.triple_space_timeout_ms == 250, "default timeout 250ms");
    ASSERT_TRUE(cfg.selection_translate_enabled, "selection translation defaults to enabled");
    ASSERT_TRUE(!cfg.selection_auto_translate, "automatic selection translation defaults to disabled");

    cfg.provider = PROVIDER_ANTHROPIC;
    safe_strcpy(cfg.api_base_url, sizeof(cfg.api_base_url), "https://proxy.example.com/anthropic");
    safe_strcpy(cfg.api_key, sizeof(cfg.api_key), "sk-ant-test-123");
    safe_strcpy(cfg.model, sizeof(cfg.model), "claude-3-5-sonnet-latest");
    cfg.triple_space_timeout_ms = 9999; /* should clamp to 450 */
    cfg.selection_translate_enabled = false;
    cfg.selection_auto_translate = true;
    safe_strcpy(cfg.rewrite_prompt, sizeof(cfg.rewrite_prompt), "Line1\nLine2 \"Quote\"");
    ASSERT_TRUE(config_update_and_save(&cfg), "config_update_and_save succeeds");

    config_shutdown();

    /* Verify DPAPI encryption on disk (no plaintext key leaked in JSON) */
    FILE *fp = _wfopen(cfg_path, L"rb");
    ASSERT_TRUE(fp != NULL, "open saved config file to inspect DPAPI cipher");
    if (fp) {
        char raw_json[8192] = {0};
        size_t n = fread(raw_json, 1, sizeof(raw_json) - 1, fp);
        raw_json[n] = '\0';
        fclose(fp);
        ASSERT_TRUE(strstr(raw_json, "\"dpapi:") != NULL, "saved config encrypts api_key with dpapi: prefix");
        ASSERT_TRUE(strstr(raw_json, "sk-ant-test-123") == NULL, "saved config does not contain plaintext api_key");
    }

    ASSERT_TRUE(config_init_path(cfg_path), "reload saved config");
    AppConfig loaded;
    config_get_snapshot(&loaded);
    ASSERT_TRUE(loaded.provider == PROVIDER_ANTHROPIC, "reloaded provider anthropic");
    ASSERT_STR_EQ(loaded.api_base_url, "https://proxy.example.com/anthropic", "reloaded base url");
    ASSERT_STR_EQ(loaded.api_key, "sk-ant-test-123", "reloaded DPAPI decrypted api key");
    ASSERT_STR_EQ(loaded.model, "claude-3-5-sonnet-latest", "reloaded model");
    ASSERT_TRUE(loaded.triple_space_timeout_ms == 450, "timeout clamped to 450");
    ASSERT_TRUE(!loaded.selection_translate_enabled, "selection translation stays disabled after reload");
    ASSERT_TRUE(loaded.selection_auto_translate, "automatic selection preference survives saving while selection translation is disabled");
    ASSERT_STR_EQ(loaded.rewrite_prompt, "Line1\nLine2 \"Quote\"", "reloaded multiline prompt");
    HANDLE lock = CreateFileW(cfg_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    ASSERT_TRUE(lock != INVALID_HANDLE_VALUE, "hold current settings against replacement");
    if (lock != INVALID_HANDLE_VALUE) {
        loaded.selection_translate_enabled = true;
        ASSERT_TRUE(!config_update_and_save(&loaded), "failed file replacement reports failure");
        config_get_snapshot(&loaded);
        ASSERT_TRUE(!loaded.selection_translate_enabled, "failed save preserves active settings");
        CloseHandle(lock);
    }
    config_shutdown();

    /* Verify backward-compatible plaintext api_key manual edit in config.json */
    FILE *fp_plain = _wfopen(cfg_path, L"wb");
    if (fp_plain) {
        const char *manual_json = "{\"provider\":\"openai\",\"api_base_url\":\"https://api.deepseek.com\",\"api_key\":\"sk-manual-plain-456\",\"model\":\"deepseek-chat\"}";
        fwrite(manual_json, 1, strlen(manual_json), fp_plain);
        fclose(fp_plain);
    }
    ASSERT_TRUE(config_init_path(cfg_path), "reload manual plaintext config");
    config_get_snapshot(&loaded);
    ASSERT_STR_EQ(loaded.api_key, "sk-manual-plain-456", "manual plaintext api_key loads seamlessly");

    config_shutdown();
    fp_plain = _wfopen(cfg_path, L"wb");
    ASSERT_TRUE(fp_plain != NULL, "create malformed config fixture");
    if (fp_plain) {
        fputs("{untouched", fp_plain);
        fclose(fp_plain);
        ASSERT_TRUE(!config_init_path(cfg_path), "reject malformed config on startup");
        char raw[32] = {0};
        fp_plain = _wfopen(cfg_path, L"rb");
        if (fp_plain) {
            fread(raw, 1, sizeof(raw) - 1, fp_plain);
            fclose(fp_plain);
        }
        ASSERT_STR_EQ(raw, "{untouched", "startup preserves malformed config on disk");
        config_shutdown();
    }
    DeleteFileW(cfg_path);
}

static void test_llm_url_and_parsing(void) {
    char url[512];
    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "https://api.openai.com/v1", url, sizeof(url)), "openai /v1");
    ASSERT_STR_EQ(url, "https://api.openai.com/v1/chat/completions", "openai /v1 -> /v1/chat/completions");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "https://api.openai.com", url, sizeof(url)), "openai root");
    ASSERT_STR_EQ(url, "https://api.openai.com/v1/chat/completions", "openai root -> /v1/chat/completions");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "https://generativelanguage.googleapis.com/v1beta/openai/", url, sizeof(url)), "gemini openai");
    ASSERT_STR_EQ(url, "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions", "gemini openai endpoint");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "https://proxy.example.com/v1/chat/completions", url, sizeof(url)), "openai full path");
    ASSERT_STR_EQ(url, "https://proxy.example.com/v1/chat/completions", "keep full /chat/completions");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_ANTHROPIC, "https://api.anthropic.com", url, sizeof(url)), "anthropic root");
    ASSERT_STR_EQ(url, "https://api.anthropic.com/v1/messages", "anthropic root -> /v1/messages");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_ANTHROPIC, "https://api.anthropic.com/v1/", url, sizeof(url)), "anthropic /v1");
    ASSERT_STR_EQ(url, "https://api.anthropic.com/v1/messages", "anthropic /v1 -> /v1/messages");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_ANTHROPIC, "https://proxy.example.com/custom/messages", url, sizeof(url)), "anthropic full");
    ASSERT_STR_EQ(url, "https://proxy.example.com/custom/messages", "keep full /messages");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "localhost:11434/v1", url, sizeof(url)), "schemeless localhost");
    ASSERT_STR_EQ(url, "http://localhost:11434/v1/chat/completions", "schemeless localhost defaults to http://");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "127.0.0.1:8080", url, sizeof(url)), "schemeless 127.0.0.1");
    ASSERT_STR_EQ(url, "http://127.0.0.1:8080/v1/chat/completions", "schemeless 127.0.0.1 defaults to http://");

    ASSERT_TRUE(llm_build_endpoint_url(PROVIDER_OPENAI, "api.deepseek.com", url, sizeof(url)), "schemeless remote domain");
    ASSERT_STR_EQ(url, "https://api.deepseek.com/v1/chat/completions", "schemeless remote domain defaults to https://");

    char *text = NULL, *err = NULL;
    const char *oai_resp = "{\"choices\":[{\"message\":{\"content\":\"  Hello world!\\n\"}}]}";
    ASSERT_TRUE(llm_parse_response(PROVIDER_OPENAI, 200, oai_resp, &text, &err), "parse OpenAI response");
    ASSERT_STR_EQ(text, "Hello world!", "trimmed OpenAI output");
    free(text); free(err);

    const char *ant_resp =
        "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"internal\"},"
        "{\"type\":\"text\",\"text\":\"\xE4\xBD\xA0\xE5\xA5\xBD\"},"
        "{\"type\":\"text\",\"text\":\"\xE4\xB8\x96\xE7\x95\x8C\"}]}";
    ASSERT_TRUE(llm_parse_response(PROVIDER_ANTHROPIC, 200, ant_resp, &text, &err), "parse Anthropic thinking+text");
    ASSERT_STR_EQ(text, "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C", "Anthropic concatenates text blocks");
    free(text); free(err);

    const char *err_resp = "{\"error\":{\"message\":\"invalid_api_key\"}}";
    ASSERT_TRUE(!llm_parse_response(PROVIDER_OPENAI, 401, err_resp, &text, &err), "detect HTTP 401 error");
    ASSERT_TRUE(err && strstr(err, "401") != NULL && strstr(err, "invalid_api_key") != NULL, "format error with HTTP code");
    free(text); free(err);
}

static void test_default_thinking_options(void) {
    static const struct {
        ProviderType provider;
        const char *url;
        const char *model;
        const char *field;
    } cases[] = {
        {PROVIDER_OPENAI, "https://api.openai.com/v1", "gpt-4o-mini", NULL},
        {PROVIDER_OPENAI, "https://api.openai.com/v1", "gpt-5.5", "\"reasoning_effort\":\"none\""},
        {PROVIDER_OPENAI, "https://api.deepseek.com", "deepseek-flash", "\"thinking\":{\"type\":\"disabled\"}"},
        {PROVIDER_OPENAI, "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen3.7-plus", "\"enable_thinking\":false"},
        {PROVIDER_OPENAI, "https://openrouter.ai/api/v1", "openai/gpt-5.5", "\"reasoning\":{\"enabled\":false}"},
        {PROVIDER_OPENAI, "https://generativelanguage.googleapis.com/v1beta/openai", "gemini-2.5-flash", "\"reasoning_effort\":\"none\""},
        {PROVIDER_OPENAI, "http://localhost:11434/v1", "qwen3:8b", "\"reasoning_effort\":\"none\""},
        {PROVIDER_ANTHROPIC, "https://api.anthropic.com", "claude-haiku-5-5", "\"thinking\":{\"type\":\"disabled\"}"},
        {PROVIDER_ANTHROPIC, "https://api.anthropic.com", "claude-sonnet-5-5", "\"thinking\":{\"type\":\"between_tools\"}"},
    };
    AppConfig cfg;
    config_set_defaults(&cfg);
    for (size_t i = 0; i < ARRAYSIZE(cases); i++) {
        cfg.provider = cases[i].provider;
        safe_strcpy(cfg.api_base_url, sizeof(cfg.api_base_url), cases[i].url);
        safe_strcpy(cfg.model, sizeof(cfg.model), cases[i].model);
        char *body = llm_build_request_json(&cfg, "test", "text", false);
        JsonValue *parsed = body ? json_parse(body) : NULL;
        ASSERT_TRUE(parsed && parsed->type == JSON_OBJECT, cases[i].model);
        if (cases[i].field) {
            ASSERT_TRUE(body && strstr(body, cases[i].field), "request sends the service's disabled-thinking option");
        } else {
            ASSERT_TRUE(body && !strstr(body, "\"reasoning_effort\""), "non-reasoning GPT model keeps its supported body");
        }
        json_free(parsed);
        free(body);
    }

    cfg.provider = PROVIDER_OPENAI;
    safe_strcpy(cfg.model, sizeof(cfg.model), "gemini-2.5-pro");
    char *out = NULL, *err = NULL;
    ASSERT_TRUE(!llm_request_sync(&cfg, "test", "text", false, &out, &err) &&
                err && strstr(err, "无法关闭思考"), "required-thinking model stops before an HTTP request");
    free(out);
    free(err);
}

static void test_mock_http_integration(int port) {
    AppConfig cfg;
    config_set_defaults(&cfg);

    /* OpenAI mock call */
    cfg.provider = PROVIDER_OPENAI;
    snprintf(cfg.api_base_url, sizeof(cfg.api_base_url), "http://127.0.0.1:%d/v1", port);
    safe_strcpy(cfg.api_key, sizeof(cfg.api_key), "test-oai-key");
    safe_strcpy(cfg.model, sizeof(cfg.model), "gpt-4o-mini");

    char *out = NULL, *err = NULL;
    bool ok = llm_request_sync(&cfg, cfg.rewrite_prompt, "\xE4\xBB\x8A\xE5\xA4\xA9\xE5\xA4\xA9\xE6\xB0\x94\xE4\xB8\x8D\xE9\x94\x99", false, &out, &err);
    ASSERT_TRUE(ok, "WinHTTP OpenAI mock request succeeds");
    ASSERT_STR_EQ(out, "The weather is nice today.", "WinHTTP OpenAI mock response matches");
    free(out); free(err);

    safe_strcpy(cfg.model, sizeof(cfg.model), "deepseek-flash");
    ok = llm_request_sync(&cfg, cfg.rewrite_prompt, "test DeepSeek request", false, &out, &err);
    ASSERT_TRUE(ok, "WinHTTP sends the DeepSeek disabled-thinking option");
    free(out); free(err);

    /* Anthropic mock call */
    cfg.provider = PROVIDER_ANTHROPIC;
    snprintf(cfg.api_base_url, sizeof(cfg.api_base_url), "http://127.0.0.1:%d/anthropic", port);
    safe_strcpy(cfg.api_key, sizeof(cfg.api_key), "test-ant-key");
    safe_strcpy(cfg.model, sizeof(cfg.model), "claude-3-5-haiku-latest");

    out = NULL; err = NULL;
    ok = llm_request_sync(&cfg, cfg.translate_prompt, "Good morning", false, &out, &err);
    ASSERT_TRUE(ok, "WinHTTP Anthropic mock request succeeds");
    ASSERT_STR_EQ(out, "\xE6\x97\xA9\xE4\xB8\x8A\xE5\xA5\xBD", "WinHTTP Anthropic mock response matches");
    free(out); free(err);
}

static void test_strict_triple_spaces(void) {
    wchar_t b1[] = L"\x4F60\x597D";
    ASSERT_TRUE(!strip_verified_triple_spaces(b1), "reject 0 trailing spaces");

    wchar_t b2[] = L"\x4F60\x597D ";
    ASSERT_TRUE(!strip_verified_triple_spaces(b2), "reject 1 trailing space");

    wchar_t b3[] = L"\x4F60\x597D  ";
    ASSERT_TRUE(!strip_verified_triple_spaces(b3), "reject 2 trailing spaces");

    wchar_t b4[] = L"\x4F60\x597D  \r\n";
    ASSERT_TRUE(!strip_verified_triple_spaces(b4), "reject 2 trailing spaces + CRLF");

    wchar_t b5[] = L"   ";
    ASSERT_TRUE(!strip_verified_triple_spaces(b5), "reject only spaces");

    wchar_t b6[] = L"    print(1)\n\x4F60\x597D  ";
    ASSERT_TRUE(!strip_verified_triple_spaces(b6), "reject leading indent + 2 trailing spaces");

    wchar_t b7[] = L"\x4F60\x597D   ";
    ASSERT_TRUE(strip_verified_triple_spaces(b7), "accept 3 trailing spaces");
    ASSERT_TRUE(wcscmp(b7, L"\x4F60\x597D") == 0, "strip 3 trailing spaces cleanly");

    wchar_t b8[] = L"\x4F60\x597D \x00A0 \r\n";
    ASSERT_TRUE(strip_verified_triple_spaces(b8), "accept 3 trailing spaces (with NBSP) + CRLF");
    ASSERT_TRUE(wcscmp(b8, L"\x4F60\x597D") == 0, "strip NBSP spaces + CRLF cleanly");

    wchar_t b9[] = L"Hello world   ";
    ASSERT_TRUE(strip_verified_triple_spaces(b9), "accept English text + 3 trailing spaces");
    ASSERT_TRUE(wcscmp(b9, L"Hello world") == 0, "strip trailing spaces leaving English text");

    wchar_t rich_tail[] = L"draft \u00a0 \u2060\u200b";
    ASSERT_TRUE(strip_verified_triple_spaces(rich_tail) && wcscmp(rich_tail, L"draft") == 0,
                "rich editor caret placeholders do not hide the last three spaces");
    wchar_t short_tail[] = L"draft \u2060 \ufeff";
    ASSERT_TRUE(!strip_verified_triple_spaces(short_tail), "editor placeholders do not count as space presses");
}

int main(int argc, char **argv) {
    test_json_parser_and_escaper();
    test_startup_registration();
    test_config_persistence();
    test_llm_url_and_parsing();
    test_default_thinking_options();
    test_strict_triple_spaces();

    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--mock-port") == 0) {
            int port = atoi(argv[i + 1]);
            if (port > 0) {
                test_mock_http_integration(port);
            }
        }
    }

    printf("Tests complete: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
