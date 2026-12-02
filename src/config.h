#ifndef GT_CONFIG_H
#define GT_CONFIG_H

#include "common.h"

typedef enum {
    PROVIDER_OPENAI = 0,
    PROVIDER_ANTHROPIC = 1
} ProviderType;

typedef struct {
    ProviderType provider;
    char api_base_url[512];
    char api_key[512];
    char model[128];
    bool triple_space_enabled;
    int  triple_space_timeout_ms;
    bool selection_translate_enabled;
    bool selection_auto_translate;
    char rewrite_prompt[2048];
    char translate_prompt[2048];
} AppConfig;

#define GT_DEFAULT_OPENAI_BASE_URL      "https://api.openai.com/v1"
#define GT_DEFAULT_OPENAI_MODEL         "gpt-4o-mini"
#define GT_DEFAULT_ANTHROPIC_BASE_URL   "https://api.anthropic.com"
#define GT_DEFAULT_ANTHROPIC_MODEL      "claude-3-5-haiku-latest"

void config_set_default_prompts(AppConfig *cfg);
void config_set_defaults(AppConfig *cfg);

bool config_init(void);
bool config_init_path(const wchar_t *custom_path);
void config_shutdown(void);

void config_get_snapshot(AppConfig *out);
bool config_update_and_save(const AppConfig *in);
void config_get_file_path_w(wchar_t *out, size_t cap);
bool config_startup_enabled(void);
bool config_set_startup_enabled(bool enabled);

#endif /* GT_CONFIG_H */
