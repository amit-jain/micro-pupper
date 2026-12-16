// HeySanta board, rebuilt for a local trial firmware with an on-device wake word.
//
// The firmware MangDang shipped (HeySanta 0.9.0, built 2025-08-31) is not published.
// This file combines the two public halves:
//   - Santa hardware (ST7789 320x240 eyes, head and hip DC motors on LEDC PWM, camera)
//     from mangdangroboticsclub/xiaozhi-esp32-client @ 4cc15ac "update PWM control for Santa";
//   - the "be quiet" and "quit" tools from mangdangroboticsclub/micro-pupper @ e257fd4,
//     whose application layer this tree is built on.
// The continuous head shake while Santa talks follows the shipped firmware's log messages.

#include "wifi_board.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "esp32_camera.h"
#include "mcp_server.h"
#include "audio/codecs/santa_audio_codec.h"
#include "emoji_display.h"

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <driver/ledc.h>
#include <wifi_station.h>
#include "driver/gpio.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include <atomic>
#include <cstdlib>

#define TAG "HeySanta"

class HeySantaBoard;
static HeySantaBoard* g_santa_board = nullptr;

static const float m1_coefficient = 1.0;
static const float m2_coefficient = 1.0;

// Head shake as decoded from the shipped firmware: motor on for 1 s, off for 1 s, never reversed.
// Reversing it at full speed (as this port first did) reset the robot unless it was on PC USB.
static const int kShakeSpeed = 87;         // slowest head speed the shipped firmware uses
static const int kShakeSliceMs = 100;      // how often a stop request is checked
static const int kShakeSlicesPerHalf = 10;
static const int kShakeMaxCycles = 150;

class HeySantaCodec : public SantaAudioCodec {
public:
    HeySantaCodec(i2c_master_bus_handle_t i2c_bus, int input_sample_rate, int output_sample_rate,
    gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din, uint8_t es7210_addr, bool input_reference)
        : SantaAudioCodec(i2c_bus, input_sample_rate, output_sample_rate,
                             mclk,  bclk,  ws,  dout,  din, es7210_addr, input_reference) {}

    virtual void EnableOutput(bool enable) override {
        SantaAudioCodec::EnableOutput(enable);
    }
};

class HeySantaBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Button boot_button_;
    Button wake_button_;
    anim::EmojiWidget* display_ = nullptr;
    Esp32Camera* camera_ = nullptr;
    bool camera_ok_ = false;
    std::atomic<bool> shaking_{false};
    std::atomic<bool> shake_task_running_{false};
    TaskHandle_t shake_task_ = nullptr;

    void Initialize_Motor(void) {
        ledc_timer_config_t ledc_timer = {
            .speed_mode       = LEDC_MODE,
            .duty_resolution  = LEDC_DUTY_RES,
            .timer_num        = LEDC_TIMER,
            .freq_hz          = LEDC_FREQUENCY,
            .clk_cfg          = LEDC_AUTO_CLK
        };
        ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));

        const uint8_t motor_ledc_channel[LEDC_CHANNEL_COUNT] = {LEDC_M1_CHANNEL_A, LEDC_M1_CHANNEL_B, LEDC_M2_CHANNEL_A, LEDC_M2_CHANNEL_B};
        const int32_t ledc_channel_pins[LEDC_CHANNEL_COUNT] = {LEDC_M1_CHANNEL_A_IO, LEDC_M1_CHANNEL_B_IO, LEDC_M2_CHANNEL_A_IO, LEDC_M2_CHANNEL_B_IO};
        for (int i = 0; i < LEDC_CHANNEL_COUNT; i++) {
            ledc_channel_config_t ledc_channel = {
                .gpio_num       = ledc_channel_pins[i],
                .speed_mode     = LEDC_MODE,
                .channel        = (ledc_channel_t)motor_ledc_channel[i],
                .intr_type      = LEDC_INTR_DISABLE,
                .timer_sel      = LEDC_TIMER,
                .duty           = 0,
                .hpoint         = 0
            };
            ESP_ERROR_CHECK(ledc_channel_config(&ledc_channel));
        }
    }

    static void set_motor_A_speed(int speed) {
        if (speed >= 0) {
            uint32_t m1a_duty = (uint32_t)((speed * m1_coefficient * 8192) / 100);
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M1_CHANNEL_A, m1a_duty));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M1_CHANNEL_A));
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M1_CHANNEL_B, 0));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M1_CHANNEL_B));
        } else {
            uint32_t m1b_duty = (uint32_t)((-speed * m1_coefficient * 8192) / 100);
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M1_CHANNEL_A, 0));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M1_CHANNEL_A));
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M1_CHANNEL_B, m1b_duty));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M1_CHANNEL_B));
        }
    }

    static void set_motor_B_speed(int speed) {
        if (speed >= 0) {
            uint32_t m2a_duty = (uint32_t)((speed * m2_coefficient * 8192) / 100);
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M2_CHANNEL_A, m2a_duty));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M2_CHANNEL_A));
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M2_CHANNEL_B, 0));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M2_CHANNEL_B));
        } else {
            uint32_t m2b_duty = (uint32_t)((-speed * m2_coefficient * 8192) / 100);
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M2_CHANNEL_A, 0));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M2_CHANNEL_A));
            ESP_ERROR_CHECK(ledc_set_duty(LEDC_MODE, LEDC_M2_CHANNEL_B, m2b_duty));
            ESP_ERROR_CHECK(ledc_update_duty(LEDC_MODE, LEDC_M2_CHANNEL_B));
        }
    }

    // motor: 1 head, 2 hip; mode: 0 slow, 1 mid, 2 fast; dir: 1 forward, -1 backward
    void movement_type(int motor, uint32_t mode, int dir) {
        int speed_head[3] = {87, 93, 100};
        int speed_hip[3] = {90, 95, 100};
        int speed;
        if (motor == 1) {
            speed = dir == 1 ? speed_head[mode] : -speed_head[mode];
            ESP_LOGI(TAG, "Setting head speed to %d", speed);
            set_motor_A_speed(speed);
        } else {
            speed = dir == 1 ? speed_hip[mode] : -speed_hip[mode];
            ESP_LOGI(TAG, "Setting hip speed to %d", speed);
            if (speed < 0) {
                speed = abs(speed);
                int step = speed / 4;
                for (int i = 1; i <= 4; i++) {
                    set_motor_B_speed(speed);  // ease off to avoid a sudden jerk
                    speed -= step;
                    vTaskDelay(25 / portTICK_PERIOD_MS);
                }
                set_motor_B_speed(0);
            } else {
                set_motor_B_speed(speed);
            }
        }
    }

    void SetHeadSpeed(int speed) {
        ESP_LOGI(TAG, "Setting head speed to %d", speed);
        set_motor_A_speed(speed);
    }

    void SetHipSpeed(int speed) {
        ESP_LOGI(TAG, "Setting hip speed to %d", speed);
        set_motor_B_speed(speed);
    }

    uint32_t unbiasedRandom3() {
        uint32_t r;
        const uint32_t upper_bound = 0xFFFFFFFF - (0xFFFFFFFF % 3);
        do {
            r = esp_random();
        } while (r >= upper_bound);
        return r % 3;
    }

    uint32_t unbiasedRandomRange(int min, int max) {
        uint32_t range = max - min + 1;
        uint32_t upper_bound = 0xFFFFFFFF - (0xFFFFFFFF % range);
        uint32_t r;
        do {
            r = esp_random();
        } while (r >= upper_bound);
        return min + (r % range);
    }

    // Stop a running head shake and wait for its task to let go of the head motor.
    void StopShakeAndWait() {
        shaking_ = false;
        for (int i = 0; i < 20 && shake_task_running_; i++) {
            vTaskDelay(pdMS_TO_TICKS(kShakeSliceMs / 2));
        }
    }

    void dance() {
        StopShakeAndWait();
        for (int i = 1; i <= 3; i++) {
            uint32_t head_mode = unbiasedRandom3();
            uint32_t hip_mode = unbiasedRandom3();
            movement_type(1, head_mode, 1);
            vTaskDelay(unbiasedRandomRange(1500, 5000) / portTICK_PERIOD_MS);
            set_motor_A_speed(0);
            vTaskDelay(unbiasedRandomRange(150, 1000) / portTICK_PERIOD_MS);
            for (int j = 0; j < 3; j++) {
                movement_type(2, hip_mode, 1);
                vTaskDelay(150 / portTICK_PERIOD_MS);
                movement_type(2, hip_mode, -1);
                vTaskDelay(150 / portTICK_PERIOD_MS);
            }
            set_motor_B_speed(0);
        }
    }

    void HeadShakeOnly() {
        StopShakeAndWait();
        ESP_LOGI(TAG, "Head shake (on/off mode)!");
        for (int i = 0; i < 50; i++) {
            set_motor_A_speed(100);
            vTaskDelay(pdMS_TO_TICKS(50));
            set_motor_A_speed(0);
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        SetHeadSpeed(0);
        ESP_LOGI(TAG, "Head shake complete!");
    }

    // One persistent task, stack and TCB in PSRAM, woken by a notification: starting a shake
    // allocates no internal RAM (internal RAM is tight with the always-on wake word AFE).
    static void ShakeTaskEntry(void* arg) {
        auto* self = static_cast<HeySantaBoard*>(arg);
        for (;;) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            self->ShakeRun();
        }
    }

    void ShakeRun() {
        if (!shaking_) {
            shake_task_running_ = false;
            return;
        }
        ESP_LOGI(TAG, "Head shake starting - will shake until manually stopped or timeout");
        int cycles = 0;
        while (shaking_ && cycles < kShakeMaxCycles) {
            // Ease in: starting at full duty resets the robot on AA batteries.
            for (int speed = 0; speed < kShakeSpeed && shaking_; speed += 6) {
                set_motor_A_speed(speed);
                vTaskDelay(pdMS_TO_TICKS(30));
            }
            for (int speed : {kShakeSpeed, 0}) {
                if (shaking_) set_motor_A_speed(speed);
                for (int i = 0; i < kShakeSlicesPerHalf && shaking_; i++) {
                    vTaskDelay(pdMS_TO_TICKS(kShakeSliceMs));
                }
            }
            cycles++;
        }
        set_motor_A_speed(0);
        if (cycles >= kShakeMaxCycles) {
            // Timed out. A manual stop has already cleared shaking_; leaving it alone
            // otherwise keeps a start that raced with the stop (its notification is pending).
            ESP_LOGI(TAG, "Auto-stopping shake: cycles=%d", cycles);
            shaking_ = false;
        }
        ESP_LOGI(TAG, "Head shake completed");
        shake_task_running_ = false;
    }

    void InitializeShakeTask() {
        if (xTaskCreateWithCaps(ShakeTaskEntry, "head_shake", 3072, this, 4, &shake_task_,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGW(TAG, "Could not create head shake task");
            shake_task_ = nullptr;
        }
    }

public:
    // Safe to call from any task; returns at once.
    void HeadShake_start() {
        if (!shake_task_ || shaking_) {
            return;
        }
        shaking_ = true;
        shake_task_running_ = true;
        xTaskNotifyGive(shake_task_);
    }

    // Safe to call from any task; the shake task stops the motor within one half cycle.
    void HeadShake_requestStop() {
        shaking_ = false;
    }

private:
    void HeadShake_stop() {
        ESP_LOGI(TAG, "stop Head shake ");
        StopShakeAndWait();
        set_motor_A_speed(0);
    }

    void HipShakeOnly() {
        StopShakeAndWait();
        ESP_LOGI(TAG, "Hip shake (on/off mode)!");
        SetHeadSpeed(0);
        for (int i = 0; i < 12; i++) {
            SetHipSpeed(100);
            vTaskDelay(150 / portTICK_PERIOD_MS);
            SetHipSpeed(0);
            vTaskDelay(50 / portTICK_PERIOD_MS);
            SetHipSpeed(-100);
            vTaskDelay(150 / portTICK_PERIOD_MS);
            SetHipSpeed(0);
            vTaskDelay(50 / portTICK_PERIOD_MS);
        }
        SetHipSpeed(0);
        ESP_LOGI(TAG, "Hip shake complete!");
    }

    void InitializeTools() {
        auto& mcp_server = McpServer::GetInstance();

        mcp_server.AddTool("self.chassis.dance", "跳舞", PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI(TAG, "Dance command received");
            dance();
            return true;
        });

        mcp_server.AddTool("self_chassis_shake_body", "摇头", PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI(TAG, "Head shake command received");
            HeadShakeOnly();
            return true;
        });

        mcp_server.AddTool("self_chassis_shake_hip", "摇屁股", PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
            ESP_LOGI(TAG, "Hip shake command received");
            HipShakeOnly();
            return true;
        });

        mcp_server.AddTool("self_chassis_shake_body_start", "摇头1", PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
            HeadShake_start();
            return true;
        });

        mcp_server.AddTool("self_chassis_shake_body_stop", "摇头2", PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
            HeadShake_stop();
            return true;
        });

        mcp_server.AddTool("self.audio.be_quiet", "Make Santa speak more quietly by setting volume to 50%%. Use when user asks Santa to be quiet, silent, or speak softer.", PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                ESP_LOGI(TAG, "BeQuiet command received - setting volume to 50%%");
                auto codec = Board::GetInstance().GetAudioCodec();
                if (codec) {
                    codec->SetOutputVolume(50);
                    return "Santa will now speak more quietly (volume set to 50%%)";
                }
                ESP_LOGW(TAG, "Audio codec not available");
                return "Audio codec not available";
            });

        mcp_server.AddTool("self.system.quit", "Quit the application and restart Santa. Use when user says goodbye, wants to end the conversation, or asks Santa to go away.", PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                ESP_LOGI(TAG, "Quit command received - sending exit command to server");
                Application::GetInstance().SendSystemCommand("exit");
                return "Ho ho ho! Santa is telling the server to end this session. See you soon!";
            });
    }

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = GPIO_NUM_40;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = GPIO_NUM_41;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        });

        wake_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        });
    }

    void InitializeSt7789Display() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = GPIO_NUM_NC;
        io_config.dc_gpio_num = GPIO_NUM_39;
        io_config.spi_mode = 2;
        io_config.pclk_hz = 80 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        // No reset wire, so this is a software reset, and the driver sends SLPOUT only 20 ms later.
        // The ST7789 datasheet (9.1.2) can require 120 ms between the two. Without this wait the eyes
        // often stayed blank after a restart that did not cut the panel's power; with it they came
        // back in 6 of 6 such restarts.
        vTaskDelay(pdMS_TO_TICKS(130));
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);

        ESP_LOGI(TAG, "Panel handle: %p, Panel IO handle: %p", panel, panel_io);
        display_ = new anim::EmojiWidget(panel, panel_io);
    }

    void InitializeCamera() {
        camera_config_t config = {};
        // Channel 5: channels 0 (backlight) and 1-4 (motors) are taken.
        config.ledc_channel = LEDC_CHANNEL_5;
        config.ledc_timer = LEDC_TIMER_1;
        config.pin_d0 = CAMERA_PIN_D0;
        config.pin_d1 = CAMERA_PIN_D1;
        config.pin_d2 = CAMERA_PIN_D2;
        config.pin_d3 = CAMERA_PIN_D3;
        config.pin_d4 = CAMERA_PIN_D4;
        config.pin_d5 = CAMERA_PIN_D5;
        config.pin_d6 = CAMERA_PIN_D6;
        config.pin_d7 = CAMERA_PIN_D7;
        config.pin_xclk = CAMERA_PIN_XCLK;
        config.pin_pclk = CAMERA_PIN_PCLK;
        config.pin_vsync = CAMERA_PIN_VSYNC;
        config.pin_href = CAMERA_PIN_HREF;
        config.pin_sccb_sda = -1;
        config.pin_sccb_scl = CAMERA_PIN_SIOC;
        config.sccb_i2c_port = 1;
        config.pin_pwdn = CAMERA_PIN_PWDN;
        config.pin_reset = CAMERA_PIN_RESET;
        config.xclk_freq_hz = XCLK_FREQ_HZ;
        config.pixel_format = PIXFORMAT_RGB565;
        config.frame_size = FRAMESIZE_VGA;
        config.jpeg_quality = 12;
        config.fb_count = 1;
        config.fb_location = CAMERA_FB_IN_PSRAM;
        config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

        camera_ = new Esp32Camera(config);
        // No camera is fitted on this unit (the shipped firmware's probe fails the same way).
        // Report none, so the "take a photo" tool is not offered to the server.
        camera_ok_ = esp_camera_sensor_get() != nullptr;
        if (!camera_ok_) {
            ESP_LOGW(TAG, "No camera sensor found; photo tool disabled");
        }
    }

public:
    HeySantaBoard() : boot_button_(BOOT_BUTTON_GPIO), wake_button_(WAKE_BUTTON_GPIO) {
        InitializeI2c();
        InitializeSpi();
        InitializeSt7789Display();
        InitializeButtons();
        // No camera is fitted; kept, with the photo tool hidden, to match the shipped start-up.
        InitializeCamera();
        Initialize_Motor();
        InitializeShakeTask();
        InitializeTools();
        GetBacklight()->RestoreBrightness();
        g_santa_board = this;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static HeySantaCodec audio_codec(i2c_bus_, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN, AUDIO_CODEC_ES7210_ADDR, AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual Camera* GetCamera() override {
        return camera_ok_ ? camera_ : nullptr;
    }
};

DECLARE_BOARD(HeySantaBoard);

// Called by the application when Santa hears speech (start) and when TTS ends (stop).
// Direct call: no MCP tool thread, no BLE round trip, no stray MCP reply to the server.
void HeySantaHeadShake(bool start) {
    if (!g_santa_board) {
        return;
    }
    if (start) {
        g_santa_board->HeadShake_start();
    } else {
        g_santa_board->HeadShake_requestStop();
    }
}
