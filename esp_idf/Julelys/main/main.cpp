#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include <esp_system.h>
#include "sdkconfig.h"
#include <esp_log.h>
#include <esp_console.h>
#include "esp_timer.h"

#include <linenoise/linenoise.h>
#include <argtable3/argtable3.h>
#include <esp_vfs_dev.h>
#include <esp_vfs_fat.h>
#include <nvs_flash.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_task_wdt.h>
#include <esp_heap_caps.h>

#include "driver/uart_vfs.h"
#include <driver/uart.h>
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

#include "driver/spi_slave.h"
#include "driver/gpio.h"

#include "led_controller.h"
#include "settings_controller.h"

#include "cmd_system.h"

#include "foundation.h"

#include "rain_sequence.h"

#include "cmd_wifi.h"
#include "ota_update.h"
#include "stream_receiver.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"

#include <vector>

#define PROMPT_STR "julelys"

#define MOUNT_PATH "/data"
#define HISTORY_PATH MOUNT_PATH "/history.txt"

static const char TAG[] = "Julelys";
const char *payload = "Julelys v3";

LedController *ledController = nullptr;
SettingsController *settingsController = nullptr;

#define NUMBER_OF_LINES CONFIG_JULELYS_NUMBER_OF_STRINGS
#define NUMBER_OF_LEDS_LINES CONFIG_JULELYS_LEDS_PER_STRING

#define RCV_HOST    SPI2_HOST
#define SPI_CS_PIN     10
#define SPI_CLK_PIN    3
#define SPI_MOSI_PIN   6
#define SPI_MISO_PIN   2

// 8 x 55 = 440 LEDs → 440 * 4 bytes = 1760 with the default string length
#define SPI_BUFFER_LEN (NUMBER_OF_LINES * NUMBER_OF_LEDS_LINES * 4)

spi_device_handle_t spi_dev;

// Timer handle til inaktivitet
esp_timer_handle_t inactivity_timer = nullptr;

// Callback når der er gået 5 sek uden SPI-trafik
void inactivity_timer_callback(void* arg) {
    ESP_LOGW("SPI", "Ingen SPI-trafik i 5 sekunder – starter RainTask");
    startupRainTask();
}

// Kaldes én gang for at oprette og starte timer
void init_inactivity_timer() {
    esp_timer_create_args_t timer_args = {
        .callback = &inactivity_timer_callback,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "inactivity_timer"
    };

    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &inactivity_timer));
    ESP_ERROR_CHECK(esp_timer_start_once(inactivity_timer, 5 * 1000000)); // 5 sek
}

// Kaldes ved hver SPI-trafik for at nulstille timeren
void reset_inactivity_timer() {
    if (inactivity_timer) {
        esp_timer_stop(inactivity_timer);
        esp_timer_start_once(inactivity_timer, 5 * 1000000); // 5 sek igen
    }
}

/* SPI counters, read by the UART status report. */
static volatile uint32_t spi_frames = 0;
static volatile uint32_t spi_ignored = 0;
static volatile uint32_t spi_errors = 0;

void spi_slave_task(void* arg) {
    uint8_t recv_buf[SPI_BUFFER_LEN];

    const int width = ledController->matrixWidth;
    const int height = ledController->matrixHeight;

    // Start timer første gang
    init_inactivity_timer();

    while (true) {
        memset(recv_buf, 0, SPI_BUFFER_LEN);

        spi_slave_transaction_t trans = {};
        trans.length = SPI_BUFFER_LEN * 8;
        trans.rx_buffer = recv_buf;

        // Blokerer indtil master sender
        esp_err_t err = spi_slave_transmit(RCV_HOST, &trans, portMAX_DELAY);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "SPI receive failed: %s", esp_err_to_name(err));
            spi_errors = spi_errors + 1;
            continue;
        }

        /* Without a Pi on J1, CS and CLK are open pins: touching them makes
         * short "transactions" out of noise. Only a complete frame counts. */
        if (trans.trans_len != SPI_BUFFER_LEN * 8) {
            spi_ignored = spi_ignored + 1;
            static int64_t last_warning = 0;
            int64_t now = esp_timer_get_time();
            if (now - last_warning > 5000000) {
                ESP_LOGW(TAG, "Ignoring %u bit SPI transfer, expected %u (noise on J1?)",
                         (unsigned)trans.trans_len, (unsigned)(SPI_BUFFER_LEN * 8));
                last_warning = now;
            }
            continue;
        }

        // Der kom trafik – nulstil 5-sekunders timer
        reset_inactivity_timer();

        // Stop regn-effekt hvis den kører
        stopRainTask();

        for (int row = 0; row < width; ++row) {
            for (int col = 0; col < height; ++col) {
                int index = (row * height + col) * 4;

                RgbwColor color(
                    recv_buf[index + 0],
                    recv_buf[index + 1],
                    recv_buf[index + 2],
                    recv_buf[index + 3]
                );

                ledController->setPixel(row, col, color);
            }
        }

        // Swap buffers atomically after complete frame is received
        ledController->swapBuffers();
        spi_frames = spi_frames + 1;
    }
}

#if !CONFIG_JULELYS_WIFI
/* Without WiFi the board has no network status. On v4 the console is on the
 * chip's USB, so UART0 (header pins 8/10) is free: report one line every
 * 5 seconds there for the Pi to read. The "JLST " prefix tells it apart from
 * the ROM's boot messages on the same pins. */
static const char *reset_reason_name(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:  return "poweron";
        case ESP_RST_EXT:      return "external";
        case ESP_RST_SW:       return "software";
        case ESP_RST_PANIC:    return "panic";
        case ESP_RST_INT_WDT:  return "int_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT:      return "wdt";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_DEEPSLEEP: return "deepsleep";
        default:               return "other";
    }
}

static void uart_status_task(void *arg) {
    const uart_port_t port = UART_NUM_0;
    uart_config_t cfg = {};
    cfg.baud_rate = 115200;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(port, 256, 512, 0, NULL, 0) != ESP_OK ||
        uart_param_config(port, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "UART0 status report unavailable");
        vTaskDelete(NULL);
    }

    const char *reset = reset_reason_name(esp_reset_reason());
    uint32_t last_frames = spi_frames;
    int64_t last_time = esp_timer_get_time();
    char line[320];
    while (true) {
        vTaskDelay(5000 / portTICK_PERIOD_MS);
        int64_t now = esp_timer_get_time();
        uint32_t frames = spi_frames;
        uint32_t fps = (uint32_t)((uint64_t)(frames - last_frames) * 1000000 / (uint64_t)(now - last_time));
        last_frames = frames;
        last_time = now;
        int n = snprintf(line, sizeof line,
            "JLST {\"version\":\"%s\",\"fps\":%lu,\"frames\":%lu,\"ignored\":%lu,\"errors\":%lu,"
            "\"idle\":%s,\"heap\":%u,\"minHeap\":%u,\"uptime\":%lu,\"reset\":\"%s\"}\n",
            esp_app_get_description()->version, (unsigned long)fps, (unsigned long)frames,
            (unsigned long)spi_ignored, (unsigned long)spi_errors, rain_stop ? "false" : "true",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_DEFAULT),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DEFAULT),
            (unsigned long)(now / 1000000), reset);
        if (n > 0) uart_write_bytes(port, line, n < (int)sizeof line ? n : (int)sizeof line - 1);
    }
}
#endif

static esp_err_t init_spi_slave_async() {
    spi_bus_config_t buscfg = {
        .mosi_io_num = SPI_MOSI_PIN,
        .miso_io_num = SPI_MISO_PIN,
        .sclk_io_num = SPI_CLK_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_BUFFER_LEN
    };

    spi_slave_interface_config_t slvcfg = {
        .spics_io_num = SPI_CS_PIN,
        .flags = 0,
        .queue_size = 1,
        .mode = 0,
        .post_setup_cb = NULL,
        .post_trans_cb = NULL
    };

    ESP_ERROR_CHECK(spi_slave_initialize(RCV_HOST, &buscfg, &slvcfg, SPI_DMA_CH_AUTO));

    /* The Pi header is often left empty, and then these are open pins. Keep CS
     * inactive (high) and the clock and data in their mode 0 idle level (low),
     * so noise does not start transfers. */
    gpio_set_pull_mode((gpio_num_t)SPI_CS_PIN, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode((gpio_num_t)SPI_CLK_PIN, GPIO_PULLDOWN_ONLY);
    gpio_set_pull_mode((gpio_num_t)SPI_MOSI_PIN, GPIO_PULLDOWN_ONLY);
    ESP_LOGI(TAG, "SPI-slave initialiseret");

    xTaskCreate(spi_slave_task, "spi_slave_task", 8192, NULL, 5, NULL);
    return ESP_OK;
}

static void initialize_filesystem(void) {
    static wl_handle_t wl_handle;
    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = true,
        .max_files = 4,
        .allocation_unit_size = 4096
    };

    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(MOUNT_PATH, "storage", &mount_config, &wl_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount FATFS (%s)", esp_err_to_name(err));
    }
}

static void initialize_nvs(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void initialize_console(void) {
    fflush(stdout);
    fsync(fileno(stdout));
    setvbuf(stdin, NULL, _IONBF, 0);

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    /* v4: the console is on the chip's own USB (no USB-UART bridge). */
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_CR);
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_CRLF);
    usb_serial_jtag_driver_config_t usb_config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb_config));
    usb_serial_jtag_vfs_use_driver();
#else
    uart_vfs_dev_port_set_rx_line_endings((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CRLF);

    const uart_config_t uart_config = {
        .baud_rate = CONFIG_ESP_CONSOLE_UART_BAUDRATE,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
#if SOC_UART_SUPPORT_REF_TICK
        .source_clk = UART_SCLK_REF_TICK,
#elif SOC_UART_SUPPORT_XTAL_CLK
        .source_clk = UART_SCLK_XTAL,
#endif
    };
    ESP_ERROR_CHECK(uart_driver_install((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, 256, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, &uart_config));
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
#endif

    esp_console_config_t console_config = {
        .max_cmdline_length = 256,
        .max_cmdline_args = 8,
#if CONFIG_LOG_COLORS
        .hint_color = atoi(LOG_COLOR_CYAN)
#endif
    };
    ESP_ERROR_CHECK(esp_console_init(&console_config));
    linenoiseSetMultiLine(1);
    linenoiseSetCompletionCallback(&esp_console_get_completion);
    linenoiseSetHintsCallback((linenoiseHintsCallback*) &esp_console_get_hint);
    linenoiseHistorySetMaxLen(100);
    linenoiseSetMaxLineLen(console_config.max_cmdline_length);
    linenoiseAllowEmpty(false);
    linenoiseHistoryLoad(HISTORY_PATH);
}

void setup() {
    settingsController = new SettingsController();
    ledController = new LedController(GPIO_NUM_7, NUMBER_OF_LINES, NUMBER_OF_LEDS_LINES);
}


#if CONFIG_JULELYS_WIFI
/* Joining the AP blocks for up to 10 seconds, so do it off the main task and
 * let the console come up meanwhile. The stream task is started regardless -
 * it binds INADDR_ANY and simply sits idle until the link is up, so a later
 * 'join' from the console starts working without a restart. */
static void wifi_startup_task(void *arg) {
    if (wifi_join_from_settings()) {
        ESP_LOGI(TAG, "WiFi connected, IP %s", get_ip());
    } else {
        ESP_LOGW(TAG, "No WiFi connection - use 'join <ssid> <password>' to configure");
    }

    vTaskDelete(NULL);
}

void startupNetworkStream() {
    /* The socket API asserts inside lwIP if the TCP/IP stack has not been
     * brought up, so this has to happen before the stream task binds - and
     * regardless of whether we have credentials to join with. */
    wifi_stack_init();

    xTaskCreate(wifi_startup_task, "wifi_startup_task", 4096, NULL, 5, NULL);
    startupStreamTask();
    startupOtaUpdate();
}
#endif

void startupTasks() {
    ledController->startupLoopTask();
    startupRainTask();
}

extern "C" void app_main(void) {
    setup();

    initialize_nvs();
    initialize_filesystem();
    initialize_console();

    esp_console_register_help_command();
    register_system();
#if CONFIG_JULELYS_WIFI
    register_wifi();
#endif

    startupTasks();
    init_spi_slave_async();
#if CONFIG_JULELYS_WIFI
    startupNetworkStream();
#else
    /* A HAT build without WiFi: frames come over SPI and the Pi flashes the
     * board over UART. Nothing here can confirm an OTA image, so accept the
     * running one rather than leave it pending. */
    esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "WiFi disabled: frames over SPI, updates over the Pi's UART");
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    xTaskCreate(uart_status_task, "uart_status", 3072, NULL, 3, NULL);
#endif
#endif

#if CONFIG_LOG_COLORS
    const char* prompt = LOG_COLOR_I PROMPT_STR "> " LOG_RESET_COLOR;
#else
    const char* prompt = PROMPT_STR "> ";
#endif

    printf("\n"
           "ESP-IDF Console\n"
           "Type 'help' for a list of commands.\n"
           "Use UP/DOWN to browse history, TAB to autocomplete.\n");

    if (linenoiseProbe()) {
        printf("Terminal does not support escape sequences.\n");
        linenoiseSetDumbMode(1);
#if CONFIG_LOG_COLORS
        prompt = PROMPT_STR "> ";
#endif
    }

    while (true) {
        char* line = linenoise(prompt);
        if (line == NULL) {
            /* No terminal attached (USB not open, or nothing on the UART).
             * Keep waiting, so a terminal opened later still gets a prompt -
             * otherwise 'join' needs a terminal open across the boot. */
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        if (strlen(line) > 0) {
            linenoiseHistoryAdd(line);
            linenoiseHistorySave(HISTORY_PATH);
        }

        int ret;
        esp_err_t err = esp_console_run(line, &ret);
        if (err == ESP_ERR_NOT_FOUND) {
            printf("Unrecognized command\n");
        } else if (err != ESP_OK) {
            printf("Error: %s\n", esp_err_to_name(err));
        }

        linenoiseFree(line);
    }

    ESP_LOGE(TAG, "Console ended");
    esp_console_deinit();
}