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
#include "join_policy.h"
#include "ota.h"
#include "hip_motion.h"
#include "panel_sync.h"
#include "remote_server.h"
#include "sleep_policy.h"
#include "start_report.h"

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <driver/ledc.h>
#include <esp_lcd_panel_commands.h>
#include <esp_rom_gpio.h>
#include <esp_rom_sys.h>
#include <esp_wifi.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <ssid_manager.h>
#include <wifi_station.h>
#include <esp_sleep.h>
#include <esp_attr.h>
#include <esp32s3/rtc.h>  // esp_rtc_get_time_us()
#include <esp_system.h>
#include <esp_timer.h>
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include <atomic>
#include <cstdlib>
#include <mutex>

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

static const int kIdleSleepSeconds = 15 * 60;

static const int kJoinTimeoutMs = 15 * 1000;  // a good join has its address within about 6 s
static const int kServerTimeoutSeconds = 5;

static const gpio_num_t kScreenClockPin = GPIO_NUM_41;
static const gpio_num_t kScreenDataPin = GPIO_NUM_40;
static const gpio_num_t kScreenDcPin = GPIO_NUM_39;

// Pins held at a fixed level during deep sleep, where they would otherwise float.
struct SleepPin {
    gpio_num_t pin;
    int level;
};
static const SleepPin kSleepPins[] = {
    {kScreenClockPin, 1},  // must stay at its idle level, see HoldScreenClock()
    {kScreenDataPin, 0},
    {kScreenDcPin, 0},
    {DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT ? 1 : 0},  // off
    {(gpio_num_t)LEDC_M1_CHANNEL_A_IO, 0},
    {(gpio_num_t)LEDC_M1_CHANNEL_B_IO, 0},
    {(gpio_num_t)LEDC_M2_CHANNEL_A_IO, 0},
    {(gpio_num_t)LEDC_M2_CHANNEL_B_IO, 0},
    {AUDIO_I2S_GPIO_BCLK, 0},
    {AUDIO_I2S_GPIO_WS, 0},
};

// Notes to himself for the next start, see StartReport(). They survive a restart, not a power cut.
static RTC_NOINIT_ATTR SleepPhase sleep_phase;
static RTC_NOINIT_ATTR uint64_t asleep_since_us;

static const char* ResetName() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return "power on";
        case ESP_RST_EXT: return "reset pin";
        case ESP_RST_SW: return "software restart";
        case ESP_RST_PANIC: return "crash";
        case ESP_RST_INT_WDT: return "interrupt watchdog";
        case ESP_RST_TASK_WDT: return "task watchdog";
        case ESP_RST_WDT: return "other watchdog";
        case ESP_RST_DEEPSLEEP: return "deep sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_USB: return "USB";
        case ESP_RST_JTAG: return "JTAG";
        case ESP_RST_PWR_GLITCH: return "power glitch";
        default: return "unknown reset";
    }
}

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
    esp_lcd_panel_handle_t panel_ = nullptr;
    const bool woke_from_sleep_ = esp_reset_reason() == ESP_RST_DEEPSLEEP;
    std::mutex sleep_mutex_;  // guards sleep_policy_
    SleepPolicy sleep_policy_{kIdleSleepSeconds};
    std::string start_report_;
    std::atomic<bool> going_to_sleep_{false};
    std::atomic<bool> napping_{false};
    esp_timer_handle_t sleep_timer_ = nullptr;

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

    // Gentle swings, as on the shipped firmware; see hip_motion.h. Never drive the hips harder.
    static void SwingHipsGently(int swings) {
        struct {
            void Set(int speed) { set_motor_B_speed(speed); }
            void Wait(int ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
        } hip;
        SwingHips(hip, swings);
    }

    void SetHeadSpeed(int speed) {
        ESP_LOGI(TAG, "Setting head speed to %d", speed);
        set_motor_A_speed(speed);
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
            static const int kHeadSpeeds[3] = {87, 93, 100};
            SetHeadSpeed(kHeadSpeeds[head_mode]);
            vTaskDelay(unbiasedRandomRange(1500, 5000) / portTICK_PERIOD_MS);
            set_motor_A_speed(0);
            vTaskDelay(unbiasedRandomRange(150, 1000) / portTICK_PERIOD_MS);
            SwingHipsGently(3);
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
        SwingHipsGently(12);
        ESP_LOGI(TAG, "Hip shake complete!");
    }

    static void DriveSleepPins() {
        for (const auto& p : kSleepPins) {
            gpio_set_level(p.pin, p.level);
            gpio_config_t cfg = {};
            cfg.pin_bit_mask = 1ULL << p.pin;
            cfg.mode = GPIO_MODE_OUTPUT;
            gpio_config(&cfg);
            gpio_set_level(p.pin, p.level);
        }
    }

    // After deep sleep the pins are still held. Drive the same levels before letting go, so
    // neither the screen nor the motors see a change.
    void ReleaseSleepPins() {
        if (!woke_from_sleep_) {
            return;
        }
        ESP_LOGI(TAG, "Woke from sleep, button mask 0x%lx", (unsigned long)esp_sleep_get_ext1_wakeup_status());
        DriveSleepPins();
        gpio_deep_sleep_hold_dis();
        for (const auto& p : kSleepPins) {
            if (p.pin != kScreenClockPin) {  // stays held until InitializeSt7789Display()
                gpio_hold_dis(p.pin);
            }
        }
    }

    // The panel has no CS wire, so it counts every rising clock edge it ever sees. One extra edge
    // leaves it reading all commands one bit out of step (eyes lit but blank) until its power is
    // cut or seven more edges arrive; a software reset does not help. SPI mode 2 idles high, so
    // the clock must never dip while the SPI driver is not in charge of it. Slips that still happen
    // (a short reset, a crash, motor noise) are undone by SyncScreen().
    static void HoldScreenClock() {
        gpio_set_level(kScreenClockPin, 1);
        gpio_set_direction(kScreenClockPin, GPIO_MODE_OUTPUT);
        esp_rom_gpio_pad_select_gpio(kScreenClockPin);  // it starts up as a JTAG pin, not driven at all
        gpio_hold_en(kScreenClockPin);
    }

    // Drives the panel's wires by hand, before the SPI driver takes them. The panel takes a bit on
    // the rising clock edge and answers on the same data wire.
    struct ScreenWires {
        void SetDc(int level) { gpio_set_level(kScreenDcPin, level); }

        void WriteBit(int bit) {
            gpio_set_direction(kScreenDataPin, GPIO_MODE_OUTPUT);
            gpio_set_level(kScreenClockPin, 0);
            gpio_set_level(kScreenDataPin, bit);
            esp_rom_delay_us(2);
            gpio_set_level(kScreenClockPin, 1);
            esp_rom_delay_us(2);
        }

        int ReadBit() {
            gpio_set_direction(kScreenDataPin, GPIO_MODE_INPUT);
            gpio_set_level(kScreenClockPin, 0);
            esp_rom_delay_us(4);
            int bit = gpio_get_level(kScreenDataPin);
            gpio_set_level(kScreenClockPin, 1);
            esp_rom_delay_us(4);
            return bit;
        }
    };

    // Call with the clock held high; leaves it held high. Anything the panel misread on the way is
    // undone by the software reset that follows.
    static void SyncScreen() {
        gpio_reset_pin(kScreenDcPin);
        gpio_reset_pin(kScreenDataPin);
        gpio_set_pull_mode(kScreenDataPin, GPIO_PULLUP_ONLY);
        gpio_set_level(kScreenDcPin, 1);
        gpio_set_level(kScreenDataPin, 1);
        gpio_set_direction(kScreenDcPin, GPIO_MODE_OUTPUT);
        gpio_set_direction(kScreenDataPin, GPIO_MODE_OUTPUT);
        gpio_hold_dis(kScreenClockPin);

        ScreenWires wires;
        int added = SyncPanel(wires);

        gpio_hold_en(kScreenClockPin);
        gpio_set_direction(kScreenDataPin, GPIO_MODE_OUTPUT);
        if (added < 0) {
            ESP_LOGE(TAG, "Screen does not answer");
        } else if (added > 0) {
            ESP_LOGW(TAG, "Screen was out of step; fixed with %d clocks", added);
        } else {
            ESP_LOGI(TAG, "Screen in step");
        }
    }

    // The button that woke him is usually let go during start-up. Ignore that press: it must not
    // open the Wi-Fi setup page, which is what a press during start-up otherwise does.
    bool IsWakeUpPress() {
        auto state = Application::GetInstance().GetDeviceState();
        return woke_from_sleep_ && (state == kDeviceStateUnknown || state == kDeviceStateStarting ||
                                    state == kDeviceStateActivating);
    }

    void CancelSleep() {
        std::lock_guard<std::mutex> lock(sleep_mutex_);
        sleep_policy_.Cancel();
    }

    void InitializeSleepTimer() {
        esp_timer_create_args_t args = {};
        args.callback = [](void* arg) { static_cast<HeySantaBoard*>(arg)->SleepTick(); };
        args.arg = this;
        args.name = "santa_sleep";
        args.skip_unhandled_events = true;
        ESP_ERROR_CHECK(esp_timer_create(&args, &sleep_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(sleep_timer_, 1000000));
    }

    void SleepTick() {
        if (going_to_sleep_) {
            return;
        }
        auto& app = Application::GetInstance();
        auto state = app.GetDeviceState();
        if (napping_) {
            if (state != kDeviceStateIdle || shaking_) {  // a message, or a dance
                WakeFromNap();
            }
            return;
        }
        SleepPolicy::Action action;
        bool requested;
        {
            std::lock_guard<std::mutex> lock(sleep_mutex_);
            action = sleep_policy_.Tick(app.CanEnterSleepMode(), state == kDeviceStateSpeaking);
            requested = sleep_policy_.requested();
        }
        if (action == SleepPolicy::Action::kHangUp) {
            if (state == kDeviceStateListening || state == kDeviceStateSpeaking) {
                app.ToggleChatState();  // closes the conversation, or stops him talking
            }
        } else if (action == SleepPolicy::Action::kSleep) {
            going_to_sleep_ = true;
            app.Schedule([this, requested]() {
                // Someone may have started talking to him since the timer fired.
                if (requested || Application::GetInstance().CanEnterSleepMode()) {
                    Nap();
                }
                CancelSleep();
                going_to_sleep_ = false;
            });
        }
    }

    // His everyday sleep: eyes dark and no movement, but running and on the Wi-Fi. In deep sleep on a
    // power bank his board lost power after a second and he started up again (2026-12-17).
    void Nap() {
        StopShakeAndWait();
        GetBacklight()->SetBrightness(0);  // fades; the saved brightness is untouched
        napping_ = true;
        ESP_LOGI(TAG, "Napping");
    }

    // False if he was not napping. May be called from any task.
    bool WakeFromNap() {
        if (!napping_.exchange(false)) {
            return false;
        }
        CancelSleep();
        // Reads a stored setting, which the Wi-Fi command task must not do: its stack is in PSRAM.
        Application::GetInstance().Schedule([this]() { GetBacklight()->RestoreBrightness(); });
        ESP_LOGI(TAG, "Awake from nap");
        return true;
    }

    // Both buttons can wake him. One that reads as pressed now would wake him at once, so wait
    // for it to be let go, and leave it out if it never is.
    uint64_t WakeButtonMask() {
        const gpio_num_t buttons[] = {BOOT_BUTTON_GPIO, WAKE_BUTTON_GPIO};
        uint64_t mask = 0;
        for (int i = 0; i < 50; i++) {
            mask = 0;
            for (auto pin : buttons) {
                if (gpio_get_level(pin) == 1) {
                    mask |= 1ULL << pin;
                }
            }
            if (mask == ((1ULL << BOOT_BUTTON_GPIO) | (1ULL << WAKE_BUTTON_GPIO))) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        return mask;
    }

    // Deep sleep, for when he cannot get onto the Wi-Fi. Runs on the main task. Returns only if
    // sleeping is not possible; waking is a fresh start.
    void EnterSleep() {
        uint64_t wake_mask = WakeButtonMask();
        ESP_LOGI(TAG, "Going to sleep, wake button mask 0x%lx", (unsigned long)wake_mask);
        if (wake_mask == 0) {
            ESP_LOGE(TAG, "No usable wake button; staying awake");
            return;
        }

        sleep_phase = SleepPhase::kGoingToSleep;
        StopShakeAndWait();
        set_motor_A_speed(0);
        set_motor_B_speed(0);

        auto& audio = Application::GetInstance().GetAudioService();
        audio.EnableVoiceProcessing(false);
        audio.EnableWakeWordDetection(false);
        vTaskDelay(pdMS_TO_TICKS(200));  // let the microphone task finish its last read
        GetAudioCodec()->EnableInput(false);
        GetAudioCodec()->EnableOutput(false);

        GetBacklight()->SetBrightness(0);  // fades; the saved brightness is untouched
        vTaskDelay(pdMS_TO_TICKS(600));
        display_->GetPlayer()->StopPlayer();
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_lcd_panel_disp_on_off(panel_, false);
        esp_lcd_panel_disp_sleep(panel_, true);

        WifiStation::GetInstance().Stop();

        DriveSleepPins();
        for (const auto& p : kSleepPins) {
            gpio_hold_en(p.pin);
        }
        gpio_deep_sleep_hold_en();

        for (auto pin : {BOOT_BUTTON_GPIO, WAKE_BUTTON_GPIO}) {
            if (wake_mask & (1ULL << pin)) {
                rtc_gpio_pullup_en(pin);
                rtc_gpio_pulldown_dis(pin);
            }
        }
        esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);  // keeps the pull-ups
        ESP_ERROR_CHECK(esp_sleep_enable_ext1_wakeup_io(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW));
        ESP_LOGI(TAG, "Asleep");
        vTaskDelay(pdMS_TO_TICKS(50));  // let the log line out
        sleep_phase = SleepPhase::kAsleep;
        asleep_since_us = esp_rtc_get_time_us();
        esp_deep_sleep_start();
    }

    // True if the server's machine answers at all; a refused connection counts, as the Wi-Fi works.
    static bool ServerAnswers() {
        Ota ota;
        std::string url = ota.GetCheckVersionUrl();
        std::string port = url.rfind("https://", 0) == 0 ? "443" : "80";
        size_t start = url.find("://");
        start = start == std::string::npos ? 0 : start + 3;
        std::string host = url.substr(start, url.find('/', start) - start);
        size_t colon = host.find(':');
        if (colon != std::string::npos) {
            port = host.substr(colon + 1);
            host.resize(colon);
        }

        addrinfo hints = {};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* address = nullptr;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &address) != 0 || address == nullptr) {
            return false;
        }
        bool answers = false;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
            if (connect(fd, address->ai_addr, address->ai_addrlen) == 0) {
                answers = true;
            } else if (errno == EINPROGRESS) {
                fd_set writable;
                FD_ZERO(&writable);
                FD_SET(fd, &writable);
                timeval timeout = {.tv_sec = kServerTimeoutSeconds, .tv_usec = 0};
                if (select(fd + 1, nullptr, &writable, nullptr, &timeout) > 0) {
                    int error = 0;
                    socklen_t length = sizeof(error);
                    getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length);
                    answers = error == 0 || error == ECONNREFUSED;
                }
            }
            close(fd);
        }
        freeaddrinfo(address);
        return answers;
    }

    // Leaves the access point; WifiStation joins again by itself when it sees the disconnect.
    static void RejoinWifi() {
        esp_wifi_disconnect();
        for (int i = 0; i < 20 && WifiStation::GetInstance().IsConnected(); i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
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

        mcp_server.AddTool("self.system.sleep",
            "Power Santa down. Use only for a direct order to Santa such as 'go to sleep', 'sleep now' or "
            "'take a nap'. Questions about sleep, and 'good night', are not orders: use continue_chat for those.",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                ESP_LOGI(TAG, "Sleep command received");
                std::lock_guard<std::mutex> lock(sleep_mutex_);
                sleep_policy_.Request();
                return "Santa falls asleep right after this answer. Say one short good night, and that "
                       "pressing his button wakes him up.";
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
        HoldScreenClock();
        SyncScreen();
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = kScreenDataPin;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = kScreenClockPin;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
        // Noise from the hip motor makes the panel miscount a clock of default strength at 80 MHz,
        // which blanks the eyes: 9 of 10 runs of three full-power hip shakes. Full strength seemed to help.
        ESP_ERROR_CHECK(gpio_set_drive_capability(kScreenClockPin, GPIO_DRIVE_CAP_3));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            if (IsWakeUpPress() || WakeFromNap()) {
                return;
            }
            CancelSleep();
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        });

        wake_button_.OnClick([this]() {
            if (IsWakeUpPress() || WakeFromNap()) {
                return;
            }
            CancelSleep();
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
        // The SPI driver sets the clock's idle level at its first transfer. The held pin hides that
        // transfer from the panel; afterwards the clock idles high and can be let go.
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(panel_io, LCD_CMD_NOP, nullptr, 0));
        gpio_hold_dis(kScreenClockPin);

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        // No reset wire, so this is a software reset, and the driver sends SLPOUT only 20 ms later.
        // The ST7789 datasheet (9.1.2) can require 120 ms between the two.
        vTaskDelay(pdMS_TO_TICKS(130));
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);

        ESP_LOGI(TAG, "Panel handle: %p, Panel IO handle: %p", panel, panel_io);
        panel_ = panel;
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
        start_report_ = StartReport(ResetName(), woke_from_sleep_, esp_sleep_get_ext1_wakeup_status(), sleep_phase,
                                    (int64_t)(esp_rtc_get_time_us() - asleep_since_us) / 1000);
        ESP_LOGI(TAG, "Start: %s", start_report_.c_str());
        sleep_phase = SleepPhase::kAwake;
        ReleaseSleepPins();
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
        InitializeSleepTimer();
        g_santa_board = this;
    }

    // Now and then a join looks fine but carries no traffic: no address, or no answer from the
    // server for minutes. Joining again beats waiting. The stock code instead opens the Wi-Fi setup
    // page after one failure and stays awake there for good, which would empty a power bank.
    virtual void StartNetwork() override {
        if (wifi_config_mode_ || SsidManager::GetInstance().GetSsidList().empty()) {
            WifiBoard::StartNetwork();
            return;
        }
        auto& station = WifiStation::GetInstance();
        station.Start();
        JoinPolicy policy;
        while (true) {
            bool has_address = station.WaitForConnected(kJoinTimeoutMs);
            bool server_answers = has_address && ServerAnswers();
            auto action = policy.Next(has_address, server_answers);
            if (action == JoinPolicy::Action::kProceed) {
                ESP_LOGI(TAG, "Wi-Fi ready, server %s", server_answers ? "answers" : "silent");
                StartRemoteServer(start_report_, [this]() { WakeFromNap(); });
                return;
            }
            ESP_LOGW(TAG, "Wi-Fi try failed: %s", has_address ? "server silent" : "no address");
            if (action == JoinPolicy::Action::kSleep) {
                EnterSleep();
                policy = JoinPolicy();  // could not sleep: keep trying
            }
            RejoinWifi();
        }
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
