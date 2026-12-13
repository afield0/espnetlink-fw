/* Shared deep-sleep controller for the console and automatic tracking. */
#include "esp_timer.h"
#include "esp_check.h"
#include "ota_manager.h"
#include "ha_webhooks.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_system.h"

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "hw_config.h"

#include "freertos/task.h"

#include "restart_tracker.h"
#include "settings_manager.h"

#include "imu_manager.h"
#include "led_manager.h"
#include "lte_upstream_pppos.h"
#include "usb_cli_console.h"

#include "main_compose.h"

// ---------------------------------------------------------------------------
// Sleep / Wake
// ---------------------------------------------------------------------------

static atomic_bool s_sleep_mode_active;
static atomic_bool s_deep_sleep_pending;
static unsigned s_deadline;
static uint64_t s_manual_us;
static StaticSemaphore_t s_done_buf;
static SemaphoreHandle_t s_done;
static int s_deep_sleep_mode;
static uint8_t s_deep_sleep_wom_threshold;

enum {
    DEEP_SLEEP_MODE_BASIC = 2,
    DEEP_SLEEP_MODE_WAKE_GPIO = 3,
    DEEP_SLEEP_MODE_IMU_WOM = 4,
};

static esp_err_t sleep_reset_wakeup_sources(void)
{
    esp_err_t err = esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    if (err != ESP_OK)
    {
        printf("Failed to clear wakeup sources: %s\n", esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}

static void usb_shutdown_and_deep_sleep(void)
{
    printf("Sleeping now.\n\n\n");
    vTaskDelay(pdMS_TO_TICKS(300));  // flush USB output

    // Deep sleep powers the USB block down automatically.
    // Explicit USB teardown here can panic because the console stack is still active.
    esp_rom_printf(">>> entering deep sleep\n");
    esp_deep_sleep_start();
    // Should never reach here
    esp_rom_printf(">>> deep sleep FAILED!\n");
}

static void sleep_power_off_peripherals(void)
{
    // Stop LTE PPPoS stack and power off modem
    printf("Stopping LTE stack...\n");
    (void)lte_upstream_pppos_stop();
    vTaskDelay(pdMS_TO_TICKS(500));

    // Ensure STATUS pin is configured as input before reading
    gpio_reset_pin(LTE_STATUS_PIN);
    gpio_set_direction(LTE_STATUS_PIN, GPIO_MODE_INPUT);

    // Ensure PWR_KEY is configured as output
    gpio_reset_pin(LTE_PWR_KEY_PIN);
    gpio_set_direction(LTE_PWR_KEY_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LTE_PWR_KEY_PIN, 0);

    // Check if modem is already off
    if (gpio_get_level(LTE_STATUS_PIN) != 0)
    {
        printf("LTE modem already OFF\n");
    }
    else
    {
        // Graceful modem power-off: 1500ms PWR_KEY pulse
        printf("Powering off LTE modem...\n");
        gpio_set_level(LTE_PWR_KEY_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(1500));
        gpio_set_level(LTE_PWR_KEY_PIN, 0);

        // Wait for STATUS pin to go HIGH (modem OFF), up to 30s
        for (int i = 0; i < 60; i++)
        {
            if (gpio_get_level(LTE_STATUS_PIN) != 0)
            {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        printf("LTE modem %s\n",
               gpio_get_level(LTE_STATUS_PIN) != 0 ? "OFF" : "still on (timeout)");
    }

    // Power off GPS module
    printf("Powering off GPS...\n");
    gpio_set_level(GPS_PWR_EN_PIN, 0);

    // Turn off the red LED (active-low: HIGH = OFF)
    gpio_set_level(LED_RED_PIN, 1);

    /* The RGB status LED dark too (WiCAN main_sleep.c parity): the AW2023
     * keeps a pattern running on its own, so a sleeping device would
     * otherwise go on "breathing green". stop() keeps the arbiter's table,
     * and the status policy's later sets only book-keep until the reboot
     * that `wake` or the wake source triggers. */
    (void)led_manager_stop();

    /* Hold the GPS module in reset while its rail is off. GPIO2 is the
     * LC76G RESET_N (it was misnamed LED_GPIO); the drive survives the
     * `wake` software reset, and gps_init releases it on the next boot. */
    gpio_reset_pin(GPS_NRST_PIN);
    gpio_set_direction(GPS_NRST_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(GPS_NRST_PIN, 0);
}

static esp_err_t prepare_mode_specific_wakeup(void)
{
    if (s_deep_sleep_mode == DEEP_SLEEP_MODE_WAKE_GPIO)
    {
        gpio_set_direction(USB_SEL_1, GPIO_MODE_OUTPUT);
        gpio_set_level(USB_SEL_1, 0);
        gpio_sleep_set_pull_mode(USB_SEL_1, GPIO_PULLDOWN_ONLY);
        gpio_pulldown_en(USB_SEL_1);
        rtc_gpio_pulldown_en(USB_SEL_1);
        gpio_hold_en(USB_SEL_1);

        rtc_gpio_init(WAKE_GPIO);
        rtc_gpio_set_direction(WAKE_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis(WAKE_GPIO);
        rtc_gpio_pullup_en(WAKE_GPIO);
        return esp_sleep_enable_ext1_wakeup_io(1ULL << WAKE_GPIO,
                                               ESP_EXT1_WAKEUP_ANY_LOW);
    }

    if (s_deep_sleep_mode == DEEP_SLEEP_MODE_IMU_WOM)
    {
        esp_rom_printf(">>> configuring WOM (%u steps)\n", (unsigned)s_deep_sleep_wom_threshold);

        /* imu_manager (WiCAN port): one call stops the detector, arms WoM
         * on INT1 and drains latched statuses (was configure+prepare). */
        esp_err_t err =
            imu_manager_prepare_wom_wake(s_deep_sleep_wom_threshold);
        if (err != ESP_OK)
        {
            return err;
        }

        esp_rom_printf(">>> arming IMU EXT0 wake\n");
        ESP_RETURN_ON_ERROR(rtc_gpio_init(IMU_INT_PIN), "sleep", "RTC wake pin");
        ESP_RETURN_ON_ERROR(rtc_gpio_set_direction(IMU_INT_PIN, RTC_GPIO_MODE_INPUT_ONLY), "sleep", "RTC wake pin");
        ESP_RETURN_ON_ERROR(rtc_gpio_pullup_dis(IMU_INT_PIN), "sleep", "RTC wake pin");
        ESP_RETURN_ON_ERROR(rtc_gpio_pulldown_en(IMU_INT_PIN), "sleep", "RTC wake pin");
        ESP_RETURN_ON_ERROR(esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON), "sleep", "RTC wake pin");
        return esp_sleep_enable_ext0_wakeup(IMU_INT_PIN, 1);
    }

    return ESP_OK;
}

static void deep_sleep_worker_task(void *arg)
{
    bool automatic = s_deadline != 0;
    bool poster = s_sleep_mode_active || ha_webhooks_reserve_sleep();
    bool ota = poster && ota_manager_reserve_sleep();
    bool settings = ota && settings_manager_reserve_sleep();
    bool motion = s_deep_sleep_mode == DEEP_SLEEP_MODE_IMU_WOM;
    if (!settings) goto abort;
    if (automatic && (s_sleep_mode_active || imu_manager_activity() != IMU_MANAGER_STATIONARY ||
                      settings_manager_is_pending_reboot("vehicle_tracking"))) goto abort;
    if (sleep_reset_wakeup_sources() != ESP_OK) goto abort;

    // Arm and validate both sources while the uplink and console still work.
    if (main_rollback_confirm("deep sleep") != ESP_OK) goto abort;
    uint64_t timer_us = s_manual_us;
    if (automatic)
    {
        int64_t remaining = (int64_t)s_deadline * 1000000 - esp_timer_get_time();
        if (remaining < 1000000) goto abort;
        timer_us = remaining;
    }
    if (timer_us && esp_sleep_enable_timer_wakeup(timer_us) != ESP_OK) goto abort;
    if (prepare_mode_specific_wakeup() != ESP_OK)
    {
        if (motion)
        {
            rtc_gpio_deinit(IMU_INT_PIN);
            if (imu_manager_start() != ESP_OK) ESP_LOGE("sleep", "IMU restore failed");
        }
        goto abort;
    }
    usb_cli_console_set_enabled(false);
    sleep_power_off_peripherals();
    if (automatic)
    {
        // Account for modem shutdown (up to 30 seconds). The first timer
        // remains armed as a fallback if the deadline cannot be adjusted.
        int64_t remaining = (int64_t)s_deadline * 1000000 - esp_timer_get_time();
        if (remaining < 1000000) remaining = 1000000;
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_sleep_enable_timer_wakeup(remaining));
    }
    usb_shutdown_and_deep_sleep();

abort:
    if (settings) settings_manager_cancel_sleep();
    if (ota) ota_manager_cancel_sleep();
    if (poster && !s_sleep_mode_active) ha_webhooks_cancel_sleep();
    ESP_LOGW("sleep", "Sleep deferred");
    if (automatic) xSemaphoreGive(s_done);
    else atomic_store(&s_deep_sleep_pending, false);
    vTaskDelete(NULL);
}

static int start_worker(int mode, unsigned deadline, uint8_t threshold, uint64_t manual_us)
{
    if (atomic_exchange(&s_deep_sleep_pending, true)) return 1;
    s_deep_sleep_mode = mode;
    s_deadline = deadline;
    s_manual_us = manual_us;
    s_deep_sleep_wom_threshold = threshold;
    if (deadline && !s_done) s_done = xSemaphoreCreateBinaryStatic(&s_done_buf);
    if (xTaskCreate(deep_sleep_worker_task, "deep_sleep", 6144, NULL, 9, NULL) != pdPASS)
    {
        atomic_store(&s_deep_sleep_pending, false);
        return 1;
    }
    if (deadline)
    {
        // Keep the poster idle until the worker aborts or the CPU sleeps.
        xSemaphoreTake(s_done, portMAX_DELAY);
        atomic_store(&s_deep_sleep_pending, false);
    }
    return 0;
}

void main_tracking_sleep(unsigned deadline_s, uint8_t threshold)
{
    if (s_sleep_mode_active || !deadline_s) return;
    int mode = threshold ? DEEP_SLEEP_MODE_IMU_WOM : DEEP_SLEEP_MODE_BASIC;
    start_worker(mode, deadline_s, threshold, 0);
}

int main_sleep_command(int argc, char **argv)
{
    if (argc < 2)
    {
        printf("sleep 1 (light), 2 [seconds], 3 (GPIO), 4 [1-255 raw steps, ~3.9 mg each]\n");
        return 1;
    }
    int mode = atoi(argv[1]);
    long value = argc >= 3 ? atol(argv[2]) : 0;
    switch (mode)
    {
        case 1:
            if (atomic_load(&s_deep_sleep_pending) || !ha_webhooks_reserve_sleep()) return 1;
            s_sleep_mode_active = true;
            sleep_power_off_peripherals();
            printf("Low-power mode active. Type 'wake' to restore.\n");
            return 0;
        case DEEP_SLEEP_MODE_BASIC:
            if (argc >= 3 && value <= 0) return 1;
            return start_worker(mode, 0, 0, (uint64_t)value * 1000000ULL);
        case DEEP_SLEEP_MODE_WAKE_GPIO:
            return start_worker(mode, 0, 0, 0);
        case DEEP_SLEEP_MODE_IMU_WOM:
            if (argc < 3) value = 50;
            if (value < 1 || value > 255) return 1;
            return start_worker(mode, 0, value, 0);
        default:
            return 1;
    }
}

int main_wake_command(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    if (!s_sleep_mode_active)
    {
        printf("Device is not in sleep mode\n");
        return 1;
    }

    printf("Waking up — rebooting to re-initialize peripherals...\n");
    vTaskDelay(pdMS_TO_TICKS(500));
    restart_tracker_restart(RESTART_TRACKER_PLANNED_REASON_POWER_WAKE,
                            RESTART_TRACKER_SOURCE_CONSOLE, 0);
    return 0;
}
