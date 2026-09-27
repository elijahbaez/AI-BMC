#ifndef AI_BMC_TINYUSB_BRIDGE_H
#define AI_BMC_TINYUSB_BRIDGE_H

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tinyusb_line_handler_t)(const char *line);

esp_err_t tinyusb_bridge_start(tinyusb_line_handler_t line_handler);
void tinyusb_bridge_send_line(const char *line);
esp_err_t tinyusb_bridge_send_bench_macro(void);
bool tinyusb_bridge_is_mounted(void);

#ifdef __cplusplus
}
#endif

#endif /* AI_BMC_TINYUSB_BRIDGE_H */
