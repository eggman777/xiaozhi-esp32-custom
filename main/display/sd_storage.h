#ifndef SD_STORAGE_H
#define SD_STORAGE_H

#include <atomic>
#include <cstdint>
#include <mutex>

#include <esp_err.h>

// Shared TF-card storage: mounts /sdcard once and hands out space info and
// directory helpers to every app (recorder, album, ...).
//
// Mount variables (Waveshare ESP32-S3-Touch-LCD-1.54): D2=13 D3=14 CMD=15
// CLK=16 D0=17 D1=18, 4-bit SDMMC on slot 1.
//
// Right after boot, Wi-Fi and the wake-word model can exhaust internal DMA
// memory, making the first mount fail with ESP_ERR_NO_MEM. In that case the
// retry loop is armed: UI ticks call Retry() until the card mounts. Any other
// error (no card inserted) leaves the board on its fallback storage.
class SdStorage {
public:
    static SdStorage& GetInstance();

    static constexpr const char* kRoot = "/sdcard";
    static constexpr int kRetryMaxAttempts = 12;
    static constexpr int64_t kRetryIntervalUs = 500 * 1000;

    // Tries to mount the card if it is not mounted yet. Returns true when the
    // card is mounted afterwards.
    bool EnsureMounted();

    // Throttled retry for the pending ESP_ERR_NO_MEM case (pass force=true to
    // skip the 500 ms spacing, e.g. when the user starts a recording). Returns
    // true only when the card just became mounted.
    bool Retry(bool force = false);

    bool Mounted() const { return mounted_.load(); }
    bool Retrying() const { return retrying_.load(); }
    // True once ESP_ERR_NO_MEM retries were exhausted.
    bool FailedLowMem() const { return mount_low_mem_failed_.load(); }

    // Re-queries FAT free space; the cached values are used by TotalBytes()
    // and FreeBytes().
    void RefreshSpace();
    uint64_t TotalBytes() const { return total_bytes_.load(); }
    uint64_t FreeBytes() const { return free_bytes_.load(); }

    // Creates one directory directly under /sdcard (e.g. "/sdcard/rec").
    bool EnsureDir(const char* abs_path);

private:
    SdStorage() = default;
    ~SdStorage() = default;
    SdStorage(const SdStorage&) = delete;
    SdStorage& operator=(const SdStorage&) = delete;

    bool MountLocked();
    void RefreshSpaceLocked();

    mutable std::mutex mutex_;
    std::atomic<bool> mounted_{false};
    bool mount_attempted_ = false;
    esp_err_t last_err_ = ESP_OK;
    int retry_attempts_left_ = 0;
    int64_t next_retry_us_ = 0;
    std::atomic<bool> retrying_{false};
    std::atomic<bool> mount_low_mem_failed_{false};
    std::atomic<uint64_t> total_bytes_{0};
    std::atomic<uint64_t> free_bytes_{0};
};

#endif  // SD_STORAGE_H
