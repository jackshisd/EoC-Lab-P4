#include <stddef.h>
#include <string.h>
#include "esp_log.h"
#include "errors.h"

static const char *TAG = "errors";

typedef struct {
    int            code;
    const char    *name;
    err_severity_t sev;
} err_entry_t;

static const err_entry_t s_table[] = {
#define X(num, id, text, sev) { num, text, sev },
    ERR_LIST(X)
#undef X
};

#define TABLE_COUNT (sizeof(s_table) / sizeof(s_table[0]))

static const err_entry_t *find_entry(int code)
{
    for (size_t i = 0; i < TABLE_COUNT; i++) {
        if (s_table[i].code == code) {
            return &s_table[i];
        }
    }
    return NULL;
}

int err_is_known(int code)
{
    return find_entry(code) != NULL;
}

const char *err_name(int code)
{
    const err_entry_t *e = find_entry(code);
    return e ? e->name : "Unknown error";
}

err_severity_t err_severity(int code)
{
    const err_entry_t *e = find_entry(code);
    return e ? e->sev : ERR_SEV_WARN;
}

char err_severity_char(int code)
{
    switch (err_severity(code)) {
    case ERR_SEV_INFO:        return 'I';
    case ERR_SEV_WARN:        return 'W';
    case ERR_SEV_RECOVERABLE: return 'R';
    case ERR_SEV_FATAL:       return 'F';
    }
    return '?';
}

int err_category(int code)
{
    return code / 100;
}

const char *err_category_name(int code)
{
    switch (err_category(code)) {
    case 1: return "System";
    case 2: return "Storage";
    case 3: return "Audio";
    case 4: return "Video";
    case 5: return "Connectivity";
    case 6: return "Input/display/clock";
    case 7: return "Pipeline";
    case 8: return "Power";
    case 9: return "Internal";
    default: return "Unknown";
    }
}

void err_report(int code, const char *detail)
{
    const char *name = err_name(code);
    char sev = err_severity_char(code);
    const char *sep = detail ? " - " : "";
    const char *txt = detail ? detail : "";

    switch (err_severity(code)) {
    case ERR_SEV_INFO:
        ESP_LOGI(TAG, "E%d %s [%c]%s%s", code, name, sev, sep, txt);
        break;
    case ERR_SEV_WARN:
        ESP_LOGW(TAG, "E%d %s [%c]%s%s", code, name, sev, sep, txt);
        break;
    default:
        ESP_LOGE(TAG, "E%d %s [%c]%s%s", code, name, sev, sep, txt);
        break;
    }
}

size_t err_table_count(void)
{
    return TABLE_COUNT;
}

int err_table_selftest(void)
{
    int problems = 0;

    for (size_t i = 0; i < TABLE_COUNT; i++) {
        const err_entry_t *a = &s_table[i];

        if (a->code < 100 || a->code > 999) {
            ESP_LOGE(TAG, "selftest: code %d is outside 100..999", a->code);
            problems++;
        }
        if (strlen(a->name) > ERR_TEXT_MAX_LEN) {
            ESP_LOGE(TAG, "selftest: E%d text \"%s\" is longer than %d characters",
                     a->code, a->name, ERR_TEXT_MAX_LEN);
            problems++;
        }
        for (size_t j = i + 1; j < TABLE_COUNT; j++) {
            if (s_table[j].code == a->code) {
                ESP_LOGE(TAG, "selftest: duplicate code E%d", a->code);
                problems++;
            }
        }
    }
    return problems;
}