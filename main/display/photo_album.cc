#include "photo_album.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/unistd.h>

#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <driver/sdmmc_host.h>

#include "jpeg_to_image.h"

#define TAG "PhotoAlbum"

// Built-in demo photos (240x240 JPEG arrays in main/assets/photos). Used when
// the card is missing or /sdcard/photos has no readable JPEGs.
extern "C" {
extern const uint8_t album_demo_01_jpg[];
extern const size_t album_demo_01_jpg_len;
extern const uint8_t album_demo_02_jpg[];
extern const size_t album_demo_02_jpg_len;
extern const uint8_t album_demo_03_jpg[];
extern const size_t album_demo_03_jpg_len;
}

namespace {

// Waveshare ESP32-S3-Touch-LCD-1.54: the microSD slot is wired to the
// ESP32-S3 SDMMC host in 4-bit mode. Pin numbers are from the vendor pinout
// table (SD_CLK=16, SD_CMD=15, SD_D0=17, SD_D1=18, SD_D2=13, SD_D3=14) and do
// not collide with LCD, touch, I2S, I2C, buttons or the battery ADC.
constexpr const char* kMountPoint = "/sdcard";
constexpr const char* kPhotoDir = "/sdcard/photos";

struct DemoBlob {
    const uint8_t* data;
    const size_t* size;
};

const DemoBlob kDemoBlobs[] = {
    {album_demo_01_jpg, &album_demo_01_jpg_len},
    {album_demo_02_jpg, &album_demo_02_jpg_len},
    {album_demo_03_jpg, &album_demo_03_jpg_len},
};
constexpr int kDemoCount = static_cast<int>(sizeof(kDemoBlobs) / sizeof(kDemoBlobs[0]));

bool HasJpegExt(const char* name) {
    const char* dot = strrchr(name, '.');
    if (dot == nullptr) {
        return false;
    }
    return strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0;
}

}  // namespace

PhotoAlbum& PhotoAlbum::GetInstance() {
    static PhotoAlbum instance;
    return instance;
}

void* PhotoAlbum::AllocPsram(size_t bytes) {
    return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

bool PhotoAlbum::EnsureMounted() {
    if (mounted_) {
        return true;
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_1;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;  // 20 MHz: ample for JPEGs, forgiving wiring

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = GPIO_NUM_16;
    slot.cmd = GPIO_NUM_15;
    slot.d0 = GPIO_NUM_17;
    slot.d1 = GPIO_NUM_18;
    slot.d2 = GPIO_NUM_13;
    slot.d3 = GPIO_NUM_14;
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
    mount_config.format_if_mount_failed = false;
    mount_config.max_files = 4;
    mount_config.allocation_unit_size = 16 * 1024;

    sdmmc_card_t* card = nullptr;
    esp_err_t err = esp_vfs_fat_sdmmc_mount(kMountPoint, &host, &slot, &mount_config, &card);
    if (err != ESP_OK) {
        // No card (or an unreadable one): expected while the album is used
        // without a TF card, so keep this at warning level and try again the
        // next time the app is opened.
        ESP_LOGW(TAG, "TF card mount failed (%s); album falls back to demo photos",
                 esp_err_to_name(err));
        return false;
    }

    mounted_ = true;
    const uint64_t capacity_mb = static_cast<uint64_t>(card->csd.capacity) *
                                 static_cast<uint64_t>(card->csd.sector_size) / (1024 * 1024);
    ESP_LOGI(TAG, "TF card mounted: %s, %llu MB", card->cid.name,
             static_cast<unsigned long long>(capacity_mb));

    // Make the drop folder exist so a freshly formatted card works without
    // any manual directory creation. EEXIST is the normal case.
    if (mkdir(kPhotoDir, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "could not create %s (errno=%d)", kPhotoDir, errno);
    }
    return true;
}

void PhotoAlbum::ScanCard() {
    count_ = 0;
    using_demo_ = false;
    if (!EnsureMounted()) {
        return;
    }

    DIR* dir = opendir(kPhotoDir);
    if (dir == nullptr) {
        ESP_LOGW(TAG, "%s not readable (errno=%d)", kPhotoDir, errno);
        return;
    }

    while (count_ < kMaxPhotos) {
        struct dirent* de = readdir(dir);
        if (de == nullptr) {
            break;
        }
        const char* name = de->d_name;
        if (name[0] == '.' || !HasJpegExt(name)) {
            continue;
        }
        Entry& e = entries_[count_];
        const int n = snprintf(e.path, sizeof(e.path), "%s/%s", kPhotoDir, name);
        if (n <= 0 || n >= static_cast<int>(sizeof(e.path))) {
            ESP_LOGW(TAG, "skip %s (name too long)", name);
            continue;
        }
        e.demo = 0;
        struct stat st = {};
        if (stat(e.path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (st.st_size <= 0 || static_cast<size_t>(st.st_size) > kMaxJpegBytes) {
            ESP_LOGW(TAG, "skip %s (%ld bytes, limit %u)", e.path,
                     static_cast<long>(st.st_size),
                     static_cast<unsigned>(kMaxJpegBytes));
            continue;
        }
        ++count_;
    }
    closedir(dir);

    if (count_ > 1) {
        qsort(entries_, count_, sizeof(Entry), [](const void* a, const void* b) {
            return strcasecmp(static_cast<const Entry*>(a)->path,
                              static_cast<const Entry*>(b)->path);
        });
    }
}

void PhotoAlbum::LoadDemo() {
    using_demo_ = true;
    count_ = kDemoCount;
    for (int i = 0; i < count_; ++i) {
        entries_[i].path[0] = '\0';
        entries_[i].demo = static_cast<uint8_t>(i);
    }
}

void PhotoAlbum::Refresh() {
    if (entries_ == nullptr) {
        entries_ = static_cast<Entry*>(AllocPsram(kMaxPhotos * sizeof(Entry)));
        if (entries_ == nullptr) {
            ESP_LOGE(TAG, "no PSRAM for the album index");
            count_ = 0;
            return;
        }
    }

    ScanCard();
    if (count_ == 0) {
        LoadDemo();
    }
    ESP_LOGI(TAG, "library: %d photo(s), source=%s, card=%s", count_,
             using_demo_ ? "demo" : "sdcard", mounted_ ? "mounted" : "none");
}

const char* PhotoAlbum::EntryName(int index) const {
    if (index < 0 || index >= count_ || entries_ == nullptr) {
        return "-";
    }
    return using_demo_ ? "demo" : entries_[index].path;
}

bool PhotoAlbum::Render(int index, uint8_t* dst) const {
    if (dst == nullptr) {
        return false;
    }
    constexpr size_t kOutBytes = static_cast<size_t>(kOutW) * kOutH * 2;
    memset(dst, 0, kOutBytes);
    if (entries_ == nullptr || index < 0 || index >= count_) {
        return false;
    }

    const Entry& e = entries_[index];
    const uint8_t* data = nullptr;
    size_t len = 0;
    uint8_t* file_buf = nullptr;

    if (using_demo_) {
        if (e.demo >= kDemoCount) {
            return false;
        }
        data = kDemoBlobs[e.demo].data;
        len = *kDemoBlobs[e.demo].size;
    } else {
        FILE* f = fopen(e.path, "rb");
        if (f == nullptr) {
            ESP_LOGW(TAG, "open failed: %s", e.path);
            return false;
        }
        fseek(f, 0, SEEK_END);
        const long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size <= 0 || static_cast<size_t>(size) > kMaxJpegBytes) {
            ESP_LOGW(TAG, "bad size %ld: %s", size, e.path);
            fclose(f);
            return false;
        }
        file_buf = static_cast<uint8_t*>(AllocPsram(static_cast<size_t>(size)));
        if (file_buf == nullptr) {
            ESP_LOGW(TAG, "no PSRAM for %ld-byte file: %s", size, e.path);
            fclose(f);
            return false;
        }
        const size_t got = fread(file_buf, 1, static_cast<size_t>(size), f);
        fclose(f);
        if (got != static_cast<size_t>(size)) {
            ESP_LOGW(TAG, "short read (%u/%ld): %s", static_cast<unsigned>(got), size, e.path);
            heap_caps_free(file_buf);
            return false;
        }
        data = file_buf;
        len = got;
    }

    const int64_t t0 = esp_timer_get_time();
    uint8_t* out = nullptr;
    size_t out_len = 0;
    size_t w = 0;
    size_t h = 0;
    size_t stride = 0;
    const esp_err_t err =
        jpeg_to_image_fit(data, len, kOutW, kOutH, &out, &out_len, &w, &h, &stride);
    if (file_buf != nullptr) {
        heap_caps_free(file_buf);
    }

    if (err != ESP_OK || out == nullptr || w == 0 || h == 0 || w > static_cast<size_t>(kOutW) ||
        h > static_cast<size_t>(kOutH) || stride < w * 2) {
        ESP_LOGW(TAG, "decode failed: %s (%s, %ux%u)", EntryName(index), esp_err_to_name(err),
                 static_cast<unsigned>(w), static_cast<unsigned>(h));
        if (out != nullptr) {
            heap_caps_free(out);
        }
        return false;
    }

    // Centre the fitted image (it may be smaller than the panel in one or both
    // axes when the source was not square) on the black backdrop.
    const int off_x = (kOutW - static_cast<int>(w)) / 2;
    const int off_y = (kOutH - static_cast<int>(h)) / 2;
    for (int y = 0; y < static_cast<int>(h); ++y) {
        memcpy(dst + (static_cast<size_t>(off_y + y) * kOutW + off_x) * 2, out + y * stride,
               w * 2);
    }
    heap_caps_free(out);

    ESP_LOGI(TAG, "show %d/%d %s (%ux%u -> %dx%d at %d,%d) in %lld ms", index + 1, count_,
             EntryName(index), static_cast<unsigned>(w), static_cast<unsigned>(h),
             static_cast<unsigned>(w), static_cast<unsigned>(h), off_x, off_y,
             static_cast<long long>((esp_timer_get_time() - t0) / 1000));
    return true;
}
