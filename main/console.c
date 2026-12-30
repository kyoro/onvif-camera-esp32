// SPDX-License-Identifier: Apache-2.0
// Serial console: the way in when the network settings are wrong.
#include "console.h"

#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "diagnostics.h"
#include "esp_check.h"
#include "esp_console.h"
#include "esp_system.h"

static int save(cJSON *j)
{
    char bad[40] = "";
    const esp_err_t err = app_config_update(j, bad, sizeof(bad), NULL);
    cJSON_Delete(j);
    if (err != ESP_OK) printf("not saved: %s %s\n", esp_err_to_name(err), bad);
    else puts("saved");
    return err != ESP_OK;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2 || argc > 3) return puts("usage: wifi NAME [PASSWORD]"), 1;
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "wifi_ssid", argv[1]);
    cJSON_AddStringToObject(j, "wifi_password", argc > 2 ? argv[2] : "");
    if (save(j)) return 1;
    esp_restart();
}

static int cmd_password(int argc, char **argv)
{
    if (argc != 2) return puts("usage: password NEW_PASSWORD"), 1;
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "password", argv[1]);
    return save(j);
}

static int cmd_status(int argc, char **argv)
{
    cJSON *j = diagnostics_status();
    char *t = cJSON_Print(j);
    cJSON_Delete(j);
    if (t) puts(t);
    free(t);
    return 0;
}

static int cmd_reset(int argc, char **argv)
{
    if (app_config_reset() == ESP_OK) esp_restart();
    return 1;
}

static int cmd_restart(int argc, char **argv) { esp_restart(); }

esp_err_t console_start(void)
{
    esp_console_repl_config_t cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    cfg.prompt = "camera>";
    cfg.max_history_len = 1; // keeps passwords out of the history
    cfg.task_stack_size = 6144;
    esp_console_repl_t *repl;
    esp_console_dev_uart_config_t uart = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&uart, &cfg, &repl), "console", "uart");
    static const esp_console_cmd_t C[] = {
        {.command = "wifi", .help = "Set the Wi-Fi network and restart: wifi NAME [PASSWORD]", .func = cmd_wifi},
        {.command = "password", .help = "Set the camera password", .func = cmd_password},
        {.command = "status", .help = "Print all measurements", .func = cmd_status},
        {.command = "factory-reset", .help = "Erase all settings and restart", .func = cmd_reset},
        {.command = "restart", .help = "Restart", .func = cmd_restart}};
    for (size_t i = 0; i < sizeof(C) / sizeof(C[0]); i++) ESP_RETURN_ON_ERROR(esp_console_cmd_register(&C[i]), "console", "command");
    return esp_console_start_repl(repl);
}
