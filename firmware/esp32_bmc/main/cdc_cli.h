#ifndef AI_BMC_CDC_CLI_H
#define AI_BMC_CDC_CLI_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t cdc_cli_start(void);
void cdc_cli_enqueue_line(const char *line);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_CDC_CLI_H */
