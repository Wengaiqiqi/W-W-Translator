#ifndef GT_LLM_CLIENT_H
#define GT_LLM_CLIENT_H

#include "config.h"

typedef struct {
    char **ids;
    size_t count;
} LlmModelList;

bool llm_build_endpoint_url(ProviderType provider, const char *base_url, char *out_url, size_t out_cap);

char *llm_build_request_json(const AppConfig *cfg,
                             const char *system_prompt,
                             const char *user_text,
                             bool is_raw_test);

bool llm_parse_response(ProviderType provider,
                        DWORD status_code,
                        const char *resp_body,
                        char **out_text,
                        char **out_err);

bool llm_request_sync(const AppConfig *cfg,
                      const char *system_prompt,
                      const char *user_text,
                      bool is_raw_test,
                      char **out_text,
                      char **out_err);

bool llm_list_models(const AppConfig *cfg, LlmModelList *models, char **out_err);
void llm_model_list_free(LlmModelList *models);

#endif /* GT_LLM_CLIENT_H */
