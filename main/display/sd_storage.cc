#include "sd_storage.h"

#include <sys/stat.h>

#include <driver/sdmmc_host.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>

#define TAG "SdStorage"

namespace {
constexpr const char* kSdDir = SdStorage::kRoot;
}

SdStorage& SdStorage::GetInstance() {
    static SdStorage instance;
    return instance;
}

bool SdStorage::MountLocked() {
    if (mounted_.load()) {
        return true;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_1;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    // Board TF slot wiring: D2=13 D3=14 CMD=15 CLK=16 D0=17 D1=18, 4-bit.
    slot.clk = GPIO_NUM_16;
    slot.cmd = GPIO_NUM_15;
    slot.d0 = GPIO_NUM_17;
    slot.d1 = GPIO_NUM_18;
    slot.d2 = GPIO_NUM_13;
    slot.d3 = GPIO_NUM_14;
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_sdmmc_mount_config_t cfg = {};
    cfg.format_if_mount_failed = false;
    cfg.max_files = 8;  // recorder files + album index/photo files
    cfg.allocation_unit_size = 16 * 1024;

    sdmmc_card_t* card = nullptr;
    const esp_err_t ret = esp_vfs_fat_sdmmc_mount(kSdDir, &host, &slot, &cfg, &card);
    mount_attempted_ = true;
    if (ret != ESP_OK) {
        last_err_ = ret;
        ESP_LOGW(TAG, "TF card mount failed: %s", esp_err_to_name(ret));
        return false;
    }
    last_err_ = ESP_OK;
    mounted_.store(true);
    retrying_.store(false);
    mount_low_mem_failed_.store(false);
    RefreshSpaceLocked();
    ESP_LOGI(TAG, "TF card mounted: total=%lluKB free=%lluKB",
             static_cast<unsigned long long>(total_bytes_.load() / 1024),
             static_cast<unsigned long long>(free_bytes_.load() / 1024));
    return true;
}

void SdStorage::RefreshSpaceLocked() {
    if (!mounted_.load()) {
        return;
    }
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    if (esp_vfs_fat_info(kSdDir, &total, &free_bytes) == ESP_OK) {
        total_bytes_.store(total);
        free_bytes_.store(free_bytes);
    }
}

void SdStorage::RefreshSpace() {
    std::lock_guard<std::mutex> lock(mutex_);
    RefreshSpaceLocked();
}

bool SdStorage::EnsureMounted() {
    if (mounted_.load()) {
        return true;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (mounted_.load()) {
        return true;
    }
    mount_low_mem_failed_.store(false);
    if (MountLocked()) {
        retry_attempts_left_ = 0;
        return true;
    }
    if (last_err_ == ESP_ERR_NO_MEM) {
        // Boot peak: keep retrying from UI ticks instead of giving up.
        retrying_.store(true);
        retry_attempts_left_ = kRetryMaxAttempts;
        next_retry_us_ = esp_timer_get_time() + kRetryIntervalUs;
        ESP_LOGI(TAG, "TF card mount out of internal RAM; retrying up to %d times",
                 kRetryMaxAttempts);
    } else {
        retrying_.store(false);
    }
    return false;
}

bool SdStorage::Retry(bool force) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!retrying_.load() || mounted_.load()) {
        return false;
    }
    if (!force && esp_timer_get_time() < next_retry_us_) {
        return false;
    }
    if (MountLocked()) {
        retry_attempts_left_ = 0;
        ESP_LOGI(TAG, "TF card mounted after mount retry");
        return true;
    }
    if (last_err_ != ESP_ERR_NO_MEM) {
        // Different error now (e.g. card removed): stop waiting.
        retrying_.store(false);
        return false;
    }
    if (--retry_attempts_left_ <= 0) {
        retrying_.store(false);
        mount_low_mem_failed_.store(true);
        ESP_LOGW(TAG, "TF card mount retries exhausted");
        return false;
    }
    next_retry_us_ = esp_timer_get_time() + kRetryIntervalUs;
    return false;
}

bool SdStorage::EnsureDir(const char* abs_path) {
    if (abs_path == nullptr || abs_path[0] == '\0' || !mounted_.load()) {
        return false;
    }
    if (mkdir(abs_path, 0775) != 0) {
        struct stat st = {};
        if (stat(abs_path, &st) != 0 || !S_ISDIR(st.st_mode)) {
            ESP_LOGW(TAG, "mkdir %s failed", abs_path);
            return false;
        }
    }
    return true;
}
