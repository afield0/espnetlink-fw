/**
 * @file main_cli_system.c
 * @brief Composite system console commands owned by the composition root
 *        (§6b): `ver`, `debug`, `system`, `reboot`, `sleep`, `wake`. Moved
 *        verbatim from usb_cli_console/usb_cli_commands.c (outputs are
 *        byte-identical), plus `factoryreset` + `yes` (2026-10-19: the
 *        WiCAN main_cli.c two-step flow over settings_manager, with the
 *        typed word `yes` as the confirmation).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "esp_chip_info.h"
#include "esp_console.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"

#include "driver/gpio.h"
#include "hw_config.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cmdline_manager.h"
#include "restart_tracker.h"
#include "settings_manager.h"

#include "gps.h"
#include "lte_upstream_pppos.h"

#include "main_compose.h"

static bool s_debug_enabled = false;

// ---------------------------------------------------------------------------
// ver / debug / system / reboot
// ---------------------------------------------------------------------------

static int cmd_ver(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("ESPNetLink USB CLI (CDC-ACM)\n");
    printf("FW %s\n", GIT_SHA);
    printf("ESP-IDF %s\n", esp_get_idf_version());
    return 0;
}

static int cmd_debug(int argc, char **argv)
{
    if (argc < 2)
    {
        printf("debug %d\n", s_debug_enabled ? 1 : 0);
        return 0;
    }

    const int v = atoi(argv[1]);
    if (v == 0)
    {
        s_debug_enabled = false;
        esp_log_level_set("*", ESP_LOG_NONE);
        printf("debug 0\n");
        return 0;
    }
    if (v == 1)
    {
        s_debug_enabled = true;
        esp_log_level_set("*", ESP_LOG_DEBUG);
        printf("debug 1\n");
        return 0;
    }

    printf("Usage: debug 0|1\n");
    return 1;
}

static int cmd_system(int argc, char **argv)
{
    if (argc < 2)
    {
        printf("Usage: system -v | -i | -s <unix_timestamp>\n");
        return 1;
    }

    if (strcmp(argv[1], "-s") == 0)
    {
        if (argc < 3)
        {
            printf("Usage: system -s <unix_timestamp>\n");
            return 1;
        }
        long ts = atol(argv[2]);
        if (ts <= 0)
        {
            printf("Invalid timestamp\n");
            return 1;
        }
        struct timeval tv = { .tv_sec = ts, .tv_usec = 0 };
        settimeofday(&tv, NULL);
        lte_upstream_pppos_mark_time_synced();

        struct tm utc;
        time_t now = ts;
        gmtime_r(&now, &utc);
        printf("System time set to %04d-%02d-%02d %02d:%02d:%02d UTC\n",
               utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
               utc.tm_hour, utc.tm_min, utc.tm_sec);

        agnss_try_inject_time();
        return 0;
    }

    if (strcmp(argv[1], "-v") == 0)
    {
        printf("espnetlink-fw_" GIT_SHA "\n");
        return 0;
    }

    if (strcmp(argv[1], "-i") == 0)
    {
        esp_chip_info_t chip;
        esp_chip_info(&chip);

        const char *model_str;
        switch (chip.model)
        {
            case CHIP_ESP32S3: model_str = "ESP32-S3"; break;
            case CHIP_ESP32S2: model_str = "ESP32-S2"; break;
            case CHIP_ESP32C3: model_str = "ESP32-C3"; break;
            case CHIP_ESP32:   model_str = "ESP32";    break;
            default:           model_str = "Unknown";  break;
        }

        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);

        char image[96];

        main_rollback_describe(image, sizeof(image));
        printf("FW version   : espnetlink-fw_" GIT_SHA "\n");
        printf("Image        : %s\n", image);
        printf("ESP-IDF      : %s\n", esp_get_idf_version());
        printf("Chip model   : %s rev %d\n", model_str, chip.revision);
        printf("CPU cores    : %d\n", chip.cores);
        printf("Free heap    : %lu bytes\n", (unsigned long)esp_get_free_heap_size());
        printf("Min free heap: %lu bytes\n", (unsigned long)esp_get_minimum_free_heap_size());
        printf("MAC (STA)    : %02X:%02X:%02X:%02X:%02X:%02X\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return 0;
    }

    printf("Usage: system -v | -i | -s <unix_timestamp>\n");
    return 1;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("Rebooting...\n");
    /* Cleanly exit CMUX/PPP so the modem returns to AT command mode.
     * Without this, the modem stays in CMUX after ESP restart and
     * modem_mgr_init has to power-cycle it (killing LTE registration). */
    (void)lte_upstream_pppos_stop_for_reboot();
    printf("\n\n\n");
    vTaskDelay(pdMS_TO_TICKS(1000));  // allow message to flush before reboot
    restart_tracker_restart(RESTART_TRACKER_PLANNED_REASON_USER_REQUEST,
                            RESTART_TRACKER_SOURCE_CONSOLE, 0);
    return 0;
}

// ---------------------------------------------------------------------------
// factoryreset: `factoryreset` prints the warning and arms a 60 s window;
// the user then types `yes` (its own command, 2026-10-19: a handler cannot
// read a follow-up line, every line goes through the dispatcher) and the
// settings partition is wiped (settings_manager_factory_reset(); /data and
// NVS stay) followed by a FACTORY_RESET reboot. `factoryreset --confirm`
// stays as the scripted alias (WiCAN main_cli.c parity). The web UI's
// POST /api/settings/factory_reset is the HTTP twin.
// ---------------------------------------------------------------------------

#define FACTORY_RESET_TIMEOUT_MS 60000 /* confirm window, WiCAN parity */

static bool s_freset_pending;
static int64_t s_freset_deadline_ms;

static int64_t uptime_ms_now(void)
{
    return (int64_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/** The armed-and-confirmed path, shared by `yes` and `factoryreset --confirm`. */
static int factory_reset_confirmed(void)
{
    if (!s_freset_pending)
    {
        printf("Nothing to confirm.\n");
        printf("Run 'factoryreset' first; it asks you to type 'yes'.\n");
        return 1;
    }

    if (uptime_ms_now() > s_freset_deadline_ms)
    {
        s_freset_pending = false;
        printf("Error: Factory reset confirmation timeout expired.\n");
        printf("Please run 'factoryreset' again to restart the process.\n");
        return 1;
    }

    printf("Starting factory reset...\n");
    printf("Deleting settings files...\n");

    esp_err_t err = settings_manager_factory_reset();

    s_freset_pending = false;

    if (err != ESP_OK)
    {
        printf("Error: factory reset failed (%s)\n", esp_err_to_name(err));
        return 1;
    }

    printf("Factory reset completed successfully.\n");
    printf("System will reboot in 3 seconds...\n");
    /* like `reboot`: leave CMUX so the modem answers AT on the next boot */
    (void)lte_upstream_pppos_stop_for_reboot();
    vTaskDelay(pdMS_TO_TICKS(3000)); /* message delivery (WiCAN parity) */
    restart_tracker_restart(RESTART_TRACKER_PLANNED_REASON_FACTORY_RESET,
                            RESTART_TRACKER_SOURCE_CONSOLE, 0);
    return 0;
}

static int cmd_factoryreset(int argc, char **argv)
{
    bool confirm = (argc >= 2 && (strcmp(argv[1], "-c") == 0 ||
                                  strcmp(argv[1], "--confirm") == 0));

    if (confirm)
    {
        return factory_reset_confirmed();
    }

    if (s_freset_pending && uptime_ms_now() <= s_freset_deadline_ms)
    {
        printf("Factory reset already pending. You have %ld seconds to confirm.\n",
               (long)((s_freset_deadline_ms - uptime_ms_now()) / 1000));
        printf("Type 'yes' to proceed or wait for the timeout.\n");
        return 0;
    }

    s_freset_pending = true;
    s_freset_deadline_ms = uptime_ms_now() + FACTORY_RESET_TIMEOUT_MS;

    printf("=== FACTORY RESET WARNING ===\n");
    printf("This will permanently delete ALL settings (WiFi, LTE APN, GPS, VPN, "
           "USB, LED, ...)\n");
    printf("and reboot to factory defaults (WiFi off, USB Ethernet + console).\n");
    printf("The AP password is generated anew on that boot (wifi_modem -k shows it).\n");
    printf("Files on /data (certificates, factory record) and NVS are NOT deleted.\n");
    printf("\n");
    printf("This action CANNOT be undone!\n");
    printf("\n");
    printf("Type 'yes' to proceed. You have 60 seconds.\n");
    printf("(scripts: factoryreset --confirm)\n");
    printf("============================\n");
    return 0;
}

/* `yes`: the answer to the factoryreset warning. Harmless at any other
   time ("Nothing to confirm"). The console matches command names exactly,
   so it is the lowercase word; the 60 s window is checked in the shared
   path. */
static int cmd_yes(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return factory_reset_confirmed();
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

esp_err_t main_cli_register_system(void)
{
    static const esp_console_cmd_t CMDS[] =
    {
        { .command = "ver",
          .help    = "Print firmware/version info",
          .hint    = NULL,
          .func    = &cmd_ver },
        { .command = "debug",
          .help    = "Enable/disable global log output (0=off, 1=on)",
          .hint    = NULL,
          .func    = &cmd_debug },
        { .command = "system",
          .help    = "System info/control: -v (version), -i (device info), -s <ts> (set time)",
          .hint    = "-v | -i | -s <unix_ts>",
          .func    = &cmd_system },
        { .command = "reboot",
          .help    = "Reboot the device",
          .hint    = NULL,
          .func    = &cmd_reboot },
        { .command = "factoryreset",
          .help    = "Wipe ALL settings to factory defaults and reboot: prints a "
                     "warning, then type 'yes' within 60 s (scripts: --confirm)",
          .hint    = "[-c|--confirm]",
          .func    = &cmd_factoryreset },
        { .command = "yes",
          .help    = "Confirm a pending factoryreset (asked for by its warning)",
          .hint    = NULL,
          .func    = &cmd_yes },
        { .command = "sleep",
          .help    = "Enter low-power mode. 1=USB active, 2=deep sleep (timer/reset), "
                     "3=deep sleep (GPIO wake), 4=motion wake (raw threshold steps)",
          .hint    = "<1|2|3> [seconds]",
          .func    = &main_sleep_command },
        { .command = "wake",
          .help    = "Wake from sleep mode 1 (reboots to re-init peripherals)",
          .hint    = NULL,
          .func    = &main_wake_command },
    };

    esp_err_t err = ESP_OK;

    for (size_t i = 0; i < sizeof(CMDS) / sizeof(CMDS[0]) && err == ESP_OK;
         i++)
    {
        err = cmdline_manager_register(&CMDS[i]);
    }

    return err;
}
