#include <cstring>
#include "display/lcd_display.h"
#include <esp_log.h>
#include "mmap_generate_emoji.h"
#include "emoji_display.h"
#include "assets/lang_config.h"

#include <esp_lcd_panel_io.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/event_groups.h>

static const char *TAG = "emoji";

// Reindeer eyes, embedded in the app (see main/CMakeLists.txt) instead of the assets partition.
extern const uint8_t deer_aaf_start[] asm("_binary_deer_aaf_start");
extern const uint8_t deer_aaf_end[] asm("_binary_deer_aaf_end");
static constexpr int kDeerAaf = -1;

namespace anim {

bool EmojiPlayer::OnFlushIoReady(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    auto* disp_drv = static_cast<anim_player_handle_t*>(user_ctx);
    anim_player_flush_ready(disp_drv);
    return true;
}

void EmojiPlayer::OnFlush(anim_player_handle_t handle, int x_start, int y_start, int x_end, int y_end, const void *color_data)
{
    auto* panel = static_cast<esp_lcd_panel_handle_t>(anim_player_get_user_data(handle));
    esp_lcd_panel_draw_bitmap(panel, x_start, y_start, x_end, y_end, color_data);
}

EmojiPlayer::EmojiPlayer(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t panel_io)
{
    ESP_LOGI(TAG, "Create EmojiPlayer, panel: %p, panel_io: %p", panel, panel_io);
    const mmap_assets_config_t assets_cfg = {
        .partition_label = "assets_A",
        .max_files = MMAP_EMOJI_FILES,
        .checksum = MMAP_EMOJI_CHECKSUM,
        .flags = {.mmap_enable = true, .full_check = true}
    };

    mmap_assets_new(&assets_cfg, &assets_handle_);

    anim_player_config_t player_cfg = {
        .flush_cb = OnFlush,
        .update_cb = NULL,
        .user_data = panel,
        .flags = {.swap = true},
        .task = ANIM_PLAYER_INIT_CONFIG()
    };

    // Keep the player on core 0, which services the SPI interrupt (the bus is initialised from
    // app_main). Unpinned, with the wake word running, a transfer-done was lost ~12 s into a song:
    // the player then waited forever, and the next SetEmotion hung the main loop.
    player_cfg.task.task_affinity = 0;
    player_handle_ = anim_player_init(&player_cfg);

    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = OnFlushIoReady,
    };
    esp_lcd_panel_io_register_event_callbacks(panel_io, &cbs, player_handle_);
    StartPlayer(MMAP_EMOJI_BLINKING_AAF, true, 10);
}

EmojiPlayer::~EmojiPlayer()
{
    if (player_handle_) {
        anim_player_update(player_handle_, PLAYER_ACTION_STOP);
        anim_player_deinit(player_handle_);
        player_handle_ = nullptr;
    }

    if (assets_handle_) {
        mmap_assets_del(assets_handle_);
        assets_handle_ = NULL;
    }
}

void EmojiPlayer::StartPlayer(int aaf, bool repeat, int fps)
{
    if (player_handle_) {
        uint32_t start, end;
        const void *src_data;
        size_t src_len;

        if (aaf == kDeerAaf) {
            src_data = deer_aaf_start;
            src_len = deer_aaf_end - deer_aaf_start;
        } else {
            src_data = mmap_assets_get_mem(assets_handle_, aaf);
            src_len = mmap_assets_get_size(assets_handle_, aaf);
        }

        anim_player_set_src_data(player_handle_, src_data, src_len);
        anim_player_get_segment(player_handle_, &start, &end);
        anim_player_set_segment(player_handle_, start, end, fps, true);
        anim_player_update(player_handle_, PLAYER_ACTION_START);
    }
}

void EmojiPlayer::StopPlayer()
{
    if (player_handle_) {
        anim_player_update(player_handle_, PLAYER_ACTION_STOP);
    }
}

EmojiWidget::EmojiWidget(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t panel_io)
{
    InitializePlayer(panel, panel_io);
}

EmojiWidget::~EmojiWidget()
{

}

void EmojiWidget::SetEmotion(const char* emotion)
{
    if (!player_) {
        return;
    }

    using Param = std::tuple<int, bool, int>;
    // Names match the [EMOTION:...] tags the local Santa server sends
    // (config/.config.yaml), each played from its own animation file.
    static const std::unordered_map<std::string, Param> emotion_map = {
         {"bell",       {MMAP_EMOJI_BELL_AAF,      true, 25}},
         {"blinking",   {MMAP_EMOJI_BLINKING_AAF,  true, 10}},
         {"cookie",     {MMAP_EMOJI_COOKIE_AAF,    true, 24}},
         {"deer",       {kDeerAaf,                 true, 18}},
         {"heart",      {MMAP_EMOJI_HEART_AAF,     true, 25}},
         {"sleep",      {MMAP_EMOJI_SLEEP_AAF,     true, 24}},
         {"snowman",    {MMAP_EMOJI_SNOWMAN_AAF,   true, 25}},
         {"star",       {MMAP_EMOJI_STAR_AAF,      true, 25}},
         {"elf",        {MMAP_EMOJI_WHOLE_ELF_AAF, true, 21}},
         {"wrong",      {MMAP_EMOJI_CROSS_AAF,     true, 24}},
         {"wrong2",     {MMAP_EMOJI_CROSS2_AAF,    true, 24}},
         {"happy",      {MMAP_EMOJI_HAPPY_AAF,     true, 24}},
         {"happy2",     {MMAP_EMOJI_HAPPY2_AAF,    true, 24}},
         {"neutral",    {MMAP_EMOJI_BLINKING_AAF,  true, 10}},
    };

    auto it = emotion_map.find(emotion);
    if (it != emotion_map.end()) {
        const auto& [aaf, repeat, fps] = it->second;
        ESP_LOGI(TAG, "Eyes: emotion %s (animation %d)", emotion, aaf);
        player_->StartPlayer(aaf, repeat, fps);
    } else {
        ESP_LOGW(TAG, "Unknown emotion: %s", emotion);
        player_->StartPlayer(MMAP_EMOJI_BLINKING_AAF, true, 10);
    }
}

void EmojiWidget::SetStatus(const char* status)
{
    if (player_) {
        if (strcmp(status, Lang::Strings::LISTENING) == 0) {
            ESP_LOGI(TAG, "Eyes: listening (star)");
            player_->StartPlayer(MMAP_EMOJI_STAR_AAF, true, 15);
        } else if (strcmp(status, Lang::Strings::STANDBY) == 0) {
            player_->StartPlayer(MMAP_EMOJI_BLINKING_AAF, true, 10);
        }
    }
}

void EmojiWidget::InitializePlayer(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t panel_io)
{
    player_ = std::make_unique<EmojiPlayer>(panel, panel_io);
}

bool EmojiWidget::Lock(int timeout_ms)
{
    return true;
}

void EmojiWidget::Unlock()
{
}

} // namespace anim
