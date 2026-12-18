#include "voice_recorder.h"

#include "application.h"
#include "audio_service.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>

#include <driver/sdmmc_host.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>

#define TAG "VoiceRecorder"

namespace {

constexpr char kMagic[4] = {'X', 'Z', 'R', 'C'};
constexpr uint16_t kVersion = 1;
constexpr uint32_t kSampleRate = 16000;
constexpr uint16_t kFrameMs = 60;
constexpr int kFrameSamples = kSampleRate / 1000 * kFrameMs;  // 960
constexpr uint32_t kMaxSdMs = 60u * 60u * 1000u;              // 60 min per clip
constexpr uint32_t kMaxMemMs = 30u * 60u * 1000u;
// 16 kbps Opus = 2000 B/s plus a 2-byte length prefix per 60 ms frame.
constexpr uint32_t kBytesPerSecondEstimate = 2400;
constexpr const char* kSdDir = "/sdcard";
constexpr const char* kRecDir = "/sdcard/rec";

bool IsAsciiSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string DefaultRecordingName(time_t t) {
    struct tm tm_now;
    localtime_r(&t, &tm_now);
    char buf[64];
    snprintf(buf, sizeof(buf), "录音 %02d-%02d %02d:%02d", tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min);
    return buf;
}

std::string MakeRecId(time_t t) {
    struct tm tm_now;
    localtime_r(&t, &tm_now);
    char buf[40];
    snprintf(buf, sizeof(buf), "rec_%04d%02d%02d_%02d%02d%02d", tm_now.tm_year + 1900,
             tm_now.tm_mon + 1, tm_now.tm_mday, tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    return buf;
}

int ComputeLevel(const int16_t* pcm, size_t samples) {
    int64_t acc = 0;
    for (size_t i = 0; i < samples; ++i) {
        int32_t s = pcm[i];
        acc += static_cast<int64_t>(s) * s;
    }
    float rms = sqrtf(static_cast<float>(acc) / static_cast<float>(samples > 0 ? samples : 1));
    int level = static_cast<int>(rms / 22.0f);
    return std::clamp(level, 0, 100);
}

}  // namespace

VoiceRecorder& VoiceRecorder::GetInstance() {
    static VoiceRecorder instance;
    return instance;
}

VoiceRecorder::VoiceRecorder() = default;

VoiceRecorder::~VoiceRecorder() {
    StopPlayback();
    if (recording_.load()) {
        StopRecording();
    }
    for (auto& b : mem_files_) {
        MemFree(b);
    }
    mem_files_.clear();
    if (enc_ != nullptr) {
        esp_opus_enc_close(enc_);
        enc_ = nullptr;
    }
    if (rec_stack_buf_ != nullptr) {
        heap_caps_free(rec_stack_buf_);
        rec_stack_buf_ = nullptr;
    }
}

// ======================= storage helpers =======================

bool VoiceRecorder::MemReserve(MemBlob& blob, size_t need) {
    if (need <= blob.cap) {
        return true;
    }
    size_t next = blob.cap > 0 ? blob.cap : 64 * 1024;
    while (next < need) {
        next *= 2;
    }
    uint8_t* p = static_cast<uint8_t*>(
        heap_caps_realloc(blob.data, next, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (p == nullptr) {
        return false;
    }
    blob.data = p;
    blob.cap = next;
    return true;
}

void VoiceRecorder::MemFree(MemBlob& blob) {
    if (blob.data != nullptr) {
        heap_caps_free(blob.data);
    }
    blob.data = nullptr;
    blob.size = 0;
    blob.cap = 0;
}

void VoiceRecorder::FillName(RecHeader* hdr, const std::string& name) {
    memset(hdr->name, 0, sizeof(hdr->name));
    size_t n = std::min(name.size(), sizeof(hdr->name) - 1);
    // Never cut in the middle of a UTF-8 sequence.
    while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) {
        --n;
    }
    memcpy(hdr->name, name.data(), n);
    hdr->name[n] = '\0';
    hdr->name_len = static_cast<uint8_t>(n);
}

void VoiceRecorder::FillHeader(RecHeader* hdr, uint32_t created_ts, const std::string& name) {
    memset(hdr, 0, sizeof(*hdr));
    memcpy(hdr->magic, kMagic, 4);
    hdr->version = kVersion;
    hdr->header_size = static_cast<uint16_t>(sizeof(RecHeader));
    hdr->sample_rate = kSampleRate;
    hdr->frame_ms = kFrameMs;
    hdr->created_ts = created_ts;
    FillName(hdr, name);
}

bool VoiceRecorder::ValidHeader(const RecHeader& hdr) {
    return memcmp(hdr.magic, kMagic, 4) == 0 && hdr.version == kVersion &&
           hdr.header_size == sizeof(RecHeader) && hdr.sample_rate == kSampleRate &&
           hdr.frame_ms == kFrameMs && hdr.name_len < sizeof(hdr.name);
}

std::string VoiceRecorder::IdFromFile(const std::string& file_name) {
    if (file_name.size() > 4 && file_name.compare(file_name.size() - 4, 4, ".rec") == 0) {
        return file_name.substr(0, file_name.size() - 4);
    }
    return file_name;
}

std::string VoiceRecorder::SdPath(const std::string& id) const {
    return std::string(kRecDir) + "/" + id + ".rec";
}

bool VoiceRecorder::MountSd() {
    if (using_sd_) {
        return true;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_1;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    // Board TF slot wiring (Waveshare ESP32-S3-Touch-LCD-1.54):
    // D2=13 D3=14 CMD=15 CLK=16 D0=17 D1=18, 4-bit SDMMC.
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
    cfg.max_files = 5;
    cfg.allocation_unit_size = 16 * 1024;

    sdmmc_card_t* card = nullptr;
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(kSdDir, &host, &slot, &cfg, &card);
    sd_mount_attempted_ = true;
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "TF card mount failed: %s (using PSRAM demo store)", esp_err_to_name(ret));
        return false;
    }
    mkdir(kRecDir, 0775);
    using_sd_ = true;
    RefreshSdSpace();
    ESP_LOGI(TAG, "TF card mounted: total=%lluKB free=%lluKB",
             static_cast<unsigned long long>(sd_total_bytes_ / 1024),
             static_cast<unsigned long long>(sd_free_bytes_ / 1024));
    return true;
}

void VoiceRecorder::RefreshSdSpace() {
    if (!using_sd_) {
        return;
    }
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    if (esp_vfs_fat_info(kSdDir, &total, &free_bytes) == ESP_OK) {
        sd_total_bytes_ = total;
        sd_free_bytes_ = free_bytes;
    }
}

void VoiceRecorder::ScanStorage() {
    std::vector<RecordingItem> found;
    if (using_sd_) {
        DIR* dir = opendir(kRecDir);
        if (dir != nullptr) {
            struct dirent* de = nullptr;
            while ((de = readdir(dir)) != nullptr) {
                std::string fn = de->d_name;
                if (fn.size() <= 4 || fn.compare(fn.size() - 4, 4, ".rec") != 0) {
                    continue;
                }
                std::string full = std::string(kRecDir) + "/" + fn;
                FILE* f = fopen(full.c_str(), "rb");
                if (f == nullptr) {
                    continue;
                }
                RecHeader hdr;
                bool ok = fread(&hdr, 1, sizeof(hdr), f) == sizeof(hdr) && ValidHeader(hdr);
                long size = 0;
                if (ok && fseek(f, 0, SEEK_END) == 0) {
                    size = ftell(f);
                }
                fclose(f);
                if (!ok) {
                    continue;
                }
                RecordingItem item;
                item.id = IdFromFile(fn);
                item.name = hdr.name_len > 0 ? std::string(hdr.name, hdr.name_len) : item.id;
                item.duration_ms = hdr.duration_ms;
                item.created_ts = hdr.created_ts;
                item.frames = hdr.frame_count;
                item.bytes = size > 0 ? static_cast<uint32_t>(size) : 0;
                found.push_back(std::move(item));
            }
            closedir(dir);
        }
    } else {
        for (const auto& b : mem_files_) {
            if (b.size < sizeof(RecHeader)) {
                continue;
            }
            RecHeader hdr;
            memcpy(&hdr, b.data, sizeof(hdr));
            if (!ValidHeader(hdr)) {
                continue;
            }
            RecordingItem item;
            item.id = b.id;
            item.name = hdr.name_len > 0 ? std::string(hdr.name, hdr.name_len) : item.id;
            item.duration_ms = hdr.duration_ms;
            item.created_ts = hdr.created_ts;
            item.frames = hdr.frame_count;
            item.bytes = static_cast<uint32_t>(b.size);
            found.push_back(std::move(item));
        }
    }
    std::sort(found.begin(), found.end(), [](const RecordingItem& a, const RecordingItem& b) {
        if (a.created_ts != b.created_ts) {
            return a.created_ts > b.created_ts;
        }
        return a.id > b.id;
    });
    {
        std::lock_guard<std::mutex> lock(mutex_);
        items_ = std::move(found);
    }
}

void VoiceRecorder::BeginSession() {
    {
        std::lock_guard<std::mutex> lock(store_mutex_);
        if (!using_sd_ && MountSd()) {
            // Mounted just now.
        } else if (using_sd_) {
            RefreshSdSpace();
        }
        ScanStorage();
    }
}

std::vector<RecordingItem> VoiceRecorder::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_;
}

bool VoiceRecorder::GetItem(const std::string& id, RecordingItem* out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& it : items_) {
        if (it.id == id) {
            if (out != nullptr) {
                *out = it;
            }
            return true;
        }
    }
    return false;
}

void VoiceRecorder::GetStorageBytes(uint64_t* total, uint64_t* free_bytes) const {
    if (total != nullptr) {
        *total = using_sd_ ? sd_total_bytes_ : kMemPoolMax;
    }
    if (free_bytes != nullptr) {
        if (using_sd_) {
            *free_bytes = sd_free_bytes_;
        } else {
            size_t used = mem_used_;
            if (recording_.load()) {
                used += rec_blob_.size;
            }
            *free_bytes = used < kMemPoolMax ? kMemPoolMax - used : 0;
        }
    }
}

bool VoiceRecorder::Rename(const std::string& id, const std::string& name) {
    const std::string safe = TrimName(name);
    if (safe.empty()) {
        return false;
    }
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& it : items_) {
            if (it.id == id) {
                found = true;
                break;
            }
        }
    }
    if (!found) {
        return false;
    }

    std::lock_guard<std::mutex> sl(store_mutex_);
    if (using_sd_) {
        std::string path = SdPath(id);
        FILE* f = fopen(path.c_str(), "r+b");
        if (f == nullptr) {
            return false;
        }
        RecHeader hdr;
        bool ok = fread(&hdr, 1, sizeof(hdr), f) == sizeof(hdr) && ValidHeader(hdr);
        if (ok) {
            FillName(&hdr, safe);
            ok = fseek(f, 0, SEEK_SET) == 0 &&
                 fwrite(&hdr, 1, sizeof(hdr), f) == sizeof(hdr);
            fflush(f);
        }
        fclose(f);
        if (!ok) {
            return false;
        }
    } else {
        bool ok = false;
        for (auto& b : mem_files_) {
            if (b.id != id || b.data == nullptr || b.size < sizeof(RecHeader)) {
                continue;
            }
            RecHeader hdr;
            memcpy(&hdr, b.data, sizeof(hdr));
            if (!ValidHeader(hdr)) {
                continue;
            }
            FillName(&hdr, safe);
            memcpy(b.data, &hdr, sizeof(hdr));
            ok = true;
            break;
        }
        if (!ok) {
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& it : items_) {
            if (it.id == id) {
                it.name = safe;
                break;
            }
        }
    }
    return true;
}

bool VoiceRecorder::Delete(const std::string& id) {
    StopPlayback();
    // Let the feeder task release its file / memory reference before removal.
    const int64_t deadline = esp_timer_get_time() + 800 * 1000;
    while (play_task_.load() != nullptr && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    bool removed = false;
    {
        std::lock_guard<std::mutex> sl(store_mutex_);
        if (using_sd_) {
            removed = remove(SdPath(id).c_str()) == 0;
            if (removed) {
                RefreshSdSpace();
            }
        } else {
            for (auto it = mem_files_.begin(); it != mem_files_.end(); ++it) {
                if (it->id == id) {
                    mem_used_ -= it->size;
                    MemFree(*it);
                    mem_files_.erase(it);
                    removed = true;
                    break;
                }
            }
        }
    }
    if (removed) {
        std::lock_guard<std::mutex> lock(mutex_);
        items_.erase(std::remove_if(items_.begin(), items_.end(),
                                    [&id](const RecordingItem& it) { return it.id == id; }),
                     items_.end());
    }
    return removed;
}

// ======================= recording =======================

uint32_t VoiceRecorder::ComputeRecordingLimitMs() const {
    uint64_t remaining_bytes = 0;
    uint32_t limit = using_sd_ ? kMaxSdMs : kMaxMemMs;
    if (using_sd_) {
        remaining_bytes = sd_free_bytes_;
    } else {
        size_t used = mem_used_;
        remaining_bytes = used < kMemPoolMax ? kMemPoolMax - used : 0;
    }
    if (remaining_bytes < 16 * 1024) {
        return 0;
    }
    uint64_t by_space = remaining_bytes * 1000ULL / kBytesPerSecondEstimate;
    if (by_space < limit) {
        limit = static_cast<uint32_t>(by_space);
    }
    return limit < 2000 ? 0 : limit;
}

uint32_t VoiceRecorder::RecordingLimitMs() const {
    if (recording_.load() && rec_limit_ms_ > 0) {
        return rec_limit_ms_;
    }
    return ComputeRecordingLimitMs();
}

uint32_t VoiceRecorder::RecordingElapsedMs() const {
    if (!recording_.load()) {
        return 0;
    }
    int64_t elapsed = (esp_timer_get_time() - rec_start_us_) / 1000;
    return elapsed > 0 ? static_cast<uint32_t>(elapsed) : 0;
}

void VoiceRecorder::GetRecordingLevels(uint8_t* out, int count) const {
    if (out == nullptr || count <= 0) {
        return;
    }
    int w = levels_w_.load();
    for (int i = 0; i < count; ++i) {
        int idx = w - count + i;
        if (idx < 0) {
            out[i] = 0;
        } else {
            out[i] = levels_[idx % kLevelSlots];
        }
    }
}

void VoiceRecorder::OnPcmFrame(const int16_t* pcm, size_t samples) {
    if (!recording_.load() || pcm == nullptr || static_cast<int>(samples) != kPcmSlotSamples ||
        pcm_ring_ == nullptr || pcm_sem_ == nullptr) {
        return;
    }
    const int level = ComputeLevel(pcm, samples);
    const int w0 = levels_w_.load();
    levels_[w0 % kLevelSlots] = static_cast<uint8_t>(level);
    levels_w_.store(w0 + 1);

    // Keep this callback light: Opus encoding has a large stack footprint and
    // runs on the dedicated writer task, never on the audio input task.
    const uint32_t w = pcm_w_.load(std::memory_order_relaxed);
    const uint32_t r = pcm_r_.load(std::memory_order_acquire);
    if (w - r >= static_cast<uint32_t>(kPcmRingSlots)) {
        rec_overflow_frames_.fetch_add(1);
        return;
    }
    int16_t* dst = pcm_ring_ + (w % kPcmRingSlots) * kPcmSlotSamples;
    memcpy(dst, pcm, kPcmSlotSamples * sizeof(int16_t));
    pcm_w_.store(w + 1, std::memory_order_release);
    xSemaphoreGive(pcm_sem_);
}

bool VoiceRecorder::RecAppend(const uint8_t* data, size_t len) {
    const uint16_t l = static_cast<uint16_t>(len);
    if (using_sd_) {
        if (rec_file_ == nullptr) {
            return false;
        }
        if (fwrite(&l, 1, 2, rec_file_) != 2) {
            return false;
        }
        if (fwrite(data, 1, len, rec_file_) != len) {
            return false;
        }
        return true;
    }
    const size_t need = rec_blob_.size + 2 + len;
    if (!MemReserve(rec_blob_, need)) {
        return false;
    }
    memcpy(rec_blob_.data + rec_blob_.size, &l, 2);
    rec_blob_.size += 2;
    memcpy(rec_blob_.data + rec_blob_.size, data, len);
    rec_blob_.size += len;
    return true;
}

void VoiceRecorder::RecWriterLoop() {
    while (true) {
        const bool got = xSemaphoreTake(pcm_sem_, pdMS_TO_TICKS(50)) == pdTRUE;
        if (!got) {
            if (rec_stop_.load()) {
                break;
            }
            continue;
        }
        const uint32_t r = pcm_r_.load(std::memory_order_relaxed);
        const uint32_t w = pcm_w_.load(std::memory_order_acquire);
        if (r >= w) {
            if (rec_stop_.load()) {
                break;
            }
            continue;
        }
        const int16_t* pcm = pcm_ring_ + (r % kPcmRingSlots) * kPcmSlotSamples;
        esp_audio_enc_in_frame_t in = {
            .buffer = reinterpret_cast<uint8_t*>(const_cast<int16_t*>(pcm)),
            .len = static_cast<uint32_t>(kPcmSlotSamples * sizeof(int16_t)),
        };
        esp_audio_enc_out_frame_t out = {
            .buffer = enc_out_.data(),
            .len = static_cast<uint32_t>(std::min(enc_out_size_, 1024)),
            .encoded_bytes = 0,
        };
        auto ret = enc_ != nullptr ? esp_opus_enc_process(enc_, &in, &out) : ESP_AUDIO_ERR_FAIL;
        pcm_r_.store(r + 1, std::memory_order_release);
        if (ret != ESP_AUDIO_ERR_OK || out.encoded_bytes == 0 || out.encoded_bytes > 1024) {
            rec_overflow_frames_.fetch_add(1);
            continue;
        }
        if (rec_io_failed_) {
            continue;
        }
        if (!RecAppend(enc_out_.data(), out.encoded_bytes)) {
            ESP_LOGE(TAG, "recording store write failed");
            rec_io_failed_ = true;
            continue;
        }
        rec_frames_++;
        rec_bytes_ += static_cast<uint32_t>(out.encoded_bytes) + 2;
    }

    // Diagnostic: remaining stack at the deepest point (peak usage), in bytes.
    ESP_LOGI(TAG, "rec_writer done: frames=%u, stack high-water=%u bytes free",
             (unsigned)rec_frames_, (unsigned)uxTaskGetStackHighWaterMark(nullptr));

    RecHeader hdr;
    FillHeader(&hdr, rec_created_ts_, rec_name_);
    hdr.frame_count = rec_frames_;
    hdr.duration_ms = rec_frames_ * kFrameMs;
    if (!rec_io_failed_) {
        if (using_sd_) {
            if (rec_file_ != nullptr) {
                if (fseek(rec_file_, 0, SEEK_SET) == 0) {
                    fwrite(&hdr, 1, sizeof(hdr), rec_file_);
                }
                fflush(rec_file_);
            }
        } else if (rec_blob_.data != nullptr && rec_blob_.size >= sizeof(hdr)) {
            memcpy(rec_blob_.data, &hdr, sizeof(hdr));
        }
    }
    if (using_sd_ && rec_file_ != nullptr) {
        fclose(rec_file_);
        rec_file_ = nullptr;
    }
    if (rec_done_sem_ != nullptr) {
        xSemaphoreGive(rec_done_sem_);
    }
    rec_task_ = nullptr;
    vTaskDelete(nullptr);
}

void VoiceRecorder::RecWriterTask(void* arg) {
    static_cast<VoiceRecorder*>(arg)->RecWriterLoop();
}

bool VoiceRecorder::StartRecording() {
    if (recording_.load()) {
        return false;
    }
    if (NamingState() != NameState::kIdle) {
        return false;
    }
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        return false;
    }
    StopPlayback();

    {
        std::lock_guard<std::mutex> lock(store_mutex_);
        if (!using_sd_ && MountSd()) {
            // TF card inserted after the page was opened.
        }
        if (using_sd_) {
            RefreshSdSpace();
        }
        ScanStorage();
    }
    rec_limit_ms_ = ComputeRecordingLimitMs();
    if (rec_limit_ms_ < 2000) {
        ESP_LOGW(TAG, "No space to record (limit=%u ms)", static_cast<unsigned>(rec_limit_ms_));
        return false;
    }

    const time_t now = time(nullptr);
    const std::string name = DefaultRecordingName(now);
    std::string id = MakeRecId(now);
    // Ensure uniqueness against the current library.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (int suffix = 2;; ++suffix) {
            bool exists = false;
            for (const auto& it : items_) {
                if (it.id == id) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                break;
            }
            char buf[16];
            snprintf(buf, sizeof(buf), "_%d", suffix);
            id = MakeRecId(now) + buf;
        }
    }

    RecHeader hdr;
    FillHeader(&hdr, static_cast<uint32_t>(now), name);

    rec_id_ = id;
    rec_name_ = name;
    rec_created_ts_ = static_cast<uint32_t>(now);
    rec_frames_ = 0;
    rec_bytes_ = 0;
    rec_io_failed_ = false;
    rec_overflow_frames_.store(0);
    levels_w_.store(0);
    memset(levels_, 0, sizeof(levels_));
    last_saved_id_.clear();

    if (using_sd_) {
        rec_file_ = fopen(SdPath(id).c_str(), "wb+");
        if (rec_file_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create %s", SdPath(id).c_str());
            return false;
        }
        if (fwrite(&hdr, 1, sizeof(hdr), rec_file_) != sizeof(hdr)) {
            fclose(rec_file_);
            rec_file_ = nullptr;
            remove(SdPath(id).c_str());
            return false;
        }
    } else {
        rec_blob_ = MemBlob{};
        rec_blob_.id = id;
        if (!MemReserve(rec_blob_, 64 * 1024)) {
            ESP_LOGE(TAG, "No PSRAM for demo recording");
            return false;
        }
        memcpy(rec_blob_.data, &hdr, sizeof(hdr));
        rec_blob_.size = sizeof(hdr);
    }

    esp_opus_enc_config_t cfg = {};
    cfg.sample_rate = kSampleRate;
    cfg.channel = ESP_AUDIO_MONO;
    cfg.bits_per_sample = ESP_AUDIO_BIT16;
    cfg.bitrate = 16000;
    cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    cfg.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    cfg.complexity = 0;
    cfg.enable_fec = false;
    cfg.enable_dtx = false;
    cfg.enable_vbr = false;
    void* enc = nullptr;
    auto ret = esp_opus_enc_open(&cfg, sizeof(cfg), &enc);
    int frame_bytes = 0;
    int out_size = 0;
    if (ret != ESP_AUDIO_ERR_OK || enc == nullptr) {
        ESP_LOGE(TAG, "Opus encoder open failed: %d", static_cast<int>(ret));
        if (using_sd_ && rec_file_ != nullptr) {
            fclose(rec_file_);
            rec_file_ = nullptr;
            remove(SdPath(id).c_str());
        } else {
            MemFree(rec_blob_);
        }
        return false;
    }
    esp_opus_enc_get_frame_size(enc, &frame_bytes, &out_size);
    if (frame_bytes != kFrameSamples * static_cast<int>(sizeof(int16_t)) || out_size <= 0) {
        ESP_LOGE(TAG, "Unexpected Opus frame size: in=%d out=%d", frame_bytes, out_size);
        esp_opus_enc_close(enc);
        if (using_sd_ && rec_file_ != nullptr) {
            fclose(rec_file_);
            rec_file_ = nullptr;
            remove(SdPath(id).c_str());
        } else {
            MemFree(rec_blob_);
        }
        return false;
    }
    enc_ = enc;
    enc_out_size_ = out_size;
    enc_out_.assign(static_cast<size_t>(out_size), 0);

    pcm_ring_ = static_cast<int16_t*>(
        heap_caps_malloc(kPcmRingSlots * kPcmSlotSamples * sizeof(int16_t),
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    pcm_sem_ = xSemaphoreCreateCounting(kPcmRingSlots, 0);
    rec_done_sem_ = xSemaphoreCreateBinary();
    auto cleanup_start_fail = [&]() {
        if (pcm_sem_ != nullptr) {
            vSemaphoreDelete(pcm_sem_);
            pcm_sem_ = nullptr;
        }
        if (rec_done_sem_ != nullptr) {
            vSemaphoreDelete(rec_done_sem_);
            rec_done_sem_ = nullptr;
        }
        if (pcm_ring_ != nullptr) {
            heap_caps_free(pcm_ring_);
            pcm_ring_ = nullptr;
        }
        esp_opus_enc_close(enc_);
        enc_ = nullptr;
        if (using_sd_ && rec_file_ != nullptr) {
            fclose(rec_file_);
            rec_file_ = nullptr;
            remove(SdPath(id).c_str());
        } else {
            MemFree(rec_blob_);
        }
    };
    if (pcm_ring_ == nullptr || pcm_sem_ == nullptr || rec_done_sem_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create recording sync objects");
        cleanup_start_fail();
        return false;
    }
    pcm_w_.store(0);
    pcm_r_.store(0);
    rec_stop_.store(false);
    rec_start_us_ = esp_timer_get_time();
    recording_.store(true);
    // esp_audio_codec README: encoder call stack needs ~40 KB (Opus is the
    // heaviest encoder); 10 KB overflowed on the very first frame. Internal
    // RAM is too fragmented for a 40 KB dynamic task stack (largest free block
    // ~21 KB), so create a static task whose stack buffer lives in PSRAM.
    constexpr size_t kRecWriterStackBytes = 40 * 1024;
    if (rec_stack_buf_ == nullptr) {
        rec_stack_buf_ = static_cast<StackType_t*>(heap_caps_aligned_alloc(
            16, kRecWriterStackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (rec_stack_buf_ == nullptr) {
        recording_.store(false);
        cleanup_start_fail();
        ESP_LOGE(TAG, "Failed to allocate PSRAM stack for recorder writer (%u bytes)",
                 (unsigned)kRecWriterStackBytes);
        return false;
    }
    rec_task_ = xTaskCreateStatic(&VoiceRecorder::RecWriterTask, "rec_writer",
                                  kRecWriterStackBytes, this, 3, rec_stack_buf_,
                                  &rec_task_tcb_);
    if (rec_task_ == nullptr) {
        recording_.store(false);
        cleanup_start_fail();
        ESP_LOGE(TAG, "Failed to start recording writer task");
        return false;
    }

    Application::GetInstance().GetAudioService().StartPcmCapture(
        [this](const int16_t* pcm, size_t samples) { OnPcmFrame(pcm, samples); });
    ESP_LOGI(TAG, "Recording started: id=%s store=%s", rec_id_.c_str(),
             using_sd_ ? "sd" : "mem");
    return true;
}

bool VoiceRecorder::StopRecording() {
    if (!recording_.load()) {
        return false;
    }
    Application::GetInstance().GetAudioService().StopPcmCapture();
    rec_stop_.store(true);
    if (pcm_sem_ != nullptr) {
        xSemaphoreGive(pcm_sem_);
    }
    if (rec_done_sem_ != nullptr) {
        xSemaphoreTake(rec_done_sem_, pdMS_TO_TICKS(3000));
    }
    // Let the finished writer task complete vTaskDelete() before its static
    // TCB and PSRAM stack buffer can be reused by a later recording.
    vTaskDelay(pdMS_TO_TICKS(2));
    if (enc_ != nullptr) {
        esp_opus_enc_close(enc_);
        enc_ = nullptr;
    }
    if (pcm_sem_ != nullptr) {
        vSemaphoreDelete(pcm_sem_);
        pcm_sem_ = nullptr;
    }
    if (rec_done_sem_ != nullptr) {
        vSemaphoreDelete(rec_done_sem_);
        rec_done_sem_ = nullptr;
    }
    if (pcm_ring_ != nullptr) {
        heap_caps_free(pcm_ring_);
        pcm_ring_ = nullptr;
    }

    const std::string id = rec_id_;
    const uint32_t frames = rec_frames_;
    const uint32_t created = rec_created_ts_;
    const bool ok = !rec_io_failed_ && frames > 0;
    recording_.store(false);

    if (!ok) {
        if (using_sd_) {
            remove(SdPath(id).c_str());
        } else {
            MemFree(rec_blob_);
        }
        ESP_LOGW(TAG, "Recording discarded (frames=%u failed=%d)", static_cast<unsigned>(frames),
                 rec_io_failed_ ? 1 : 0);
        return false;
    }

    uint32_t bytes = rec_bytes_;
    if (using_sd_) {
        struct stat st;
        if (stat(SdPath(id).c_str(), &st) == 0) {
            bytes = static_cast<uint32_t>(st.st_size);
        }
        RefreshSdSpace();
    } else {
        rec_blob_.id = id;
        mem_used_ += rec_blob_.size;
        bytes = static_cast<uint32_t>(rec_blob_.size);
        std::lock_guard<std::mutex> sl(store_mutex_);
        mem_files_.push_back(std::move(rec_blob_));
        rec_blob_ = MemBlob{};
    }

    RecordingItem item;
    item.id = id;
    item.name = rec_name_;
    item.duration_ms = frames * kFrameMs;
    item.created_ts = created;
    item.frames = frames;
    item.bytes = bytes;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        items_.insert(items_.begin(), item);
    }
    last_saved_id_ = id;
    ESP_LOGI(TAG, "Recording saved: id=%s frames=%u duration=%ums bytes=%u", id.c_str(),
             static_cast<unsigned>(frames), static_cast<unsigned>(item.duration_ms),
             static_cast<unsigned>(bytes));
    return true;
}

// ======================= playback =======================

void VoiceRecorder::OnPlaybackProgress(uint32_t playback_id, uint32_t media_position_ms) {
    if (!playing_.load() || paused_.load()) {
        return;
    }
    if (playback_id != play_playback_id_.load()) {
        return;
    }
    uint32_t total = play_total_ms_.load();
    if (total > 0 && media_position_ms > total) {
        media_position_ms = total;
    }
    play_pos_ms_.store(media_position_ms);
}

std::string VoiceRecorder::PlayingId() const {
    std::lock_guard<std::mutex> lock(play_id_mutex_);
    return playing_id_;
}

void VoiceRecorder::PlayFeedTask(void* arg) {
    FeedCtx* ctx = static_cast<FeedCtx*>(arg);
    while (!ctx->ready.load()) {
        vTaskDelay(1);
    }
    VoiceRecorder* self = ctx->self;
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    auto clear_handle = [self, me]() {
        TaskHandle_t expected = me;
        self->play_task_.compare_exchange_strong(expected, nullptr);
    };

    FILE* f = nullptr;
    const uint8_t* mem = nullptr;
    size_t mem_size = 0;
    size_t mem_pos = sizeof(RecHeader);
    const bool use_sd = self->using_sd_;
    if (use_sd) {
        f = fopen(self->SdPath(ctx->id).c_str(), "rb");
        if (f == nullptr) {
            goto finish;
        }
        if (fseek(f, sizeof(RecHeader), SEEK_SET) != 0) {
            goto finish;
        }
    } else {
        {
            std::lock_guard<std::mutex> sl(self->store_mutex_);
            for (const auto& b : self->mem_files_) {
                if (b.id == ctx->id) {
                    mem = b.data;
                    mem_size = b.size;
                    break;
                }
            }
        }
        if (mem == nullptr || mem_size <= sizeof(RecHeader)) {
            goto finish;
        }
    }

    {
        uint32_t idx = ctx->start_frame;
        // Skip frames that were already played (resume after pause).
        for (uint32_t i = 0; i < ctx->start_frame; ++i) {
            uint16_t len = 0;
            if (use_sd) {
                if (fread(&len, 1, 2, f) != 2 || len == 0) {
                    goto finish;
                }
                if (fseek(f, len, SEEK_CUR) != 0) {
                    goto finish;
                }
            } else {
                if (mem_pos + 2 > mem_size) {
                    goto finish;
                }
                memcpy(&len, mem + mem_pos, 2);
                mem_pos += 2;
                if (len == 0 || mem_pos + len > mem_size) {
                    goto finish;
                }
                mem_pos += len;
            }
        }

        while (ctx->gen == self->play_gen_.load()) {
            uint16_t len = 0;
            if (use_sd) {
                if (fread(&len, 1, 2, f) != 2 || len == 0 || len > 1024) {
                    break;
                }
            } else {
                if (mem_pos + 2 > mem_size) {
                    break;
                }
                memcpy(&len, mem + mem_pos, 2);
                mem_pos += 2;
                if (len == 0 || len > 1024 || mem_pos + len > mem_size) {
                    break;
                }
            }
            std::vector<uint8_t> payload(len);
            if (use_sd) {
                if (fread(payload.data(), 1, len, f) != len) {
                    break;
                }
            } else {
                memcpy(payload.data(), mem + mem_pos, len);
                mem_pos += len;
            }
            auto pkt = std::make_unique<AudioStreamPacket>();
            pkt->sample_rate = kSampleRate;
            pkt->frame_duration = kFrameMs;
            pkt->playback_id = ctx->playback_id;
            pkt->media_position_ms = idx * kFrameMs;
            pkt->payload = std::move(payload);
            if (!Application::GetInstance().GetAudioService().PushPacketToDecodeQueue(
                    std::move(pkt), true)) {
                break;
            }
            idx++;
        }
    }

finish:
    if (use_sd && f != nullptr) {
        fclose(f);
    }
    if (ctx->gen == self->play_gen_.load()) {
        self->feeder_done_.store(true);
    }
    clear_handle();
    delete ctx;
    vTaskDelete(nullptr);
}

bool VoiceRecorder::StartFeeder(const std::string& id, uint32_t start_frame) {
    RecordingItem item;
    if (!GetItem(id, &item) || item.frames == 0) {
        return false;
    }
    if (start_frame >= item.frames) {
        start_frame = 0;
    }
    const uint32_t gen = play_gen_.fetch_add(1) + 1;
    uint32_t pid = 0x52454000u | (gen & 0xFFFu);
    if (pid == 0) {
        pid = 1;
    }
    play_playback_id_.store(pid);
    play_total_ms_.store(item.duration_ms > 0 ? item.duration_ms : item.frames * kFrameMs);
    play_pos_ms_.store(start_frame * kFrameMs);
    {
        std::lock_guard<std::mutex> lock(play_id_mutex_);
        playing_id_ = id;
    }
    feeder_done_.store(false);
    paused_.store(false);
    playing_.store(true);

    auto* ctx = new FeedCtx();
    ctx->self = this;
    ctx->id = id;
    ctx->start_frame = start_frame;
    ctx->gen = gen;
    ctx->playback_id = pid;
    TaskHandle_t th = nullptr;
    if (xTaskCreate(&VoiceRecorder::PlayFeedTask, "rec_play", 4096, ctx, 3, &th) != pdPASS) {
        delete ctx;
        playing_.store(false);
        return false;
    }
    play_task_.store(th);
    ctx->ready.store(true);
    return true;
}

bool VoiceRecorder::Play(const std::string& id) {
    StopPlayback();
    auto& audio = Application::GetInstance().GetAudioService();
    audio.ResetDecoder();
    return StartFeeder(id, 0);
}

void VoiceRecorder::PausePlayback() {
    if (!playing_.load() || paused_.load()) {
        return;
    }
    paused_.store(true);
    play_gen_.fetch_add(1);  // invalidates the feeder task
    Application::GetInstance().GetAudioService().ResetDecoder();
}

void VoiceRecorder::ResumePlayback() {
    if (!playing_.load() || !paused_.load()) {
        return;
    }
    const std::string id = PlayingId();
    RecordingItem item;
    if (id.empty() || !GetItem(id, &item)) {
        StopPlayback();
        return;
    }
    uint32_t frame = play_pos_ms_.load() / kFrameMs;
    if (frame >= item.frames) {
        frame = 0;
    }
    Application::GetInstance().GetAudioService().ResetDecoder();
    if (!StartFeeder(id, frame)) {
        StopPlayback();
    }
}

void VoiceRecorder::TogglePlayback() {
    if (!playing_.load()) {
        return;
    }
    if (paused_.load()) {
        ResumePlayback();
    } else {
        PausePlayback();
    }
}

void VoiceRecorder::StopPlayback() {
    if (!playing_.load() && play_task_.load() == nullptr) {
        return;
    }
    play_gen_.fetch_add(1);
    playing_.store(false);
    paused_.store(false);
    feeder_done_.store(false);
    play_pos_ms_.store(0);
    play_playback_id_.store(0);
    {
        std::lock_guard<std::mutex> lock(play_id_mutex_);
        playing_id_.clear();
    }
    Application::GetInstance().GetAudioService().ResetDecoder();
}

// ======================= voice naming =======================

std::string VoiceRecorder::TrimName(const std::string& raw) {
    size_t b = 0;
    size_t e = raw.size();
    while (b < e && IsAsciiSpace(raw[b])) {
        ++b;
    }
    while (e > b && IsAsciiSpace(raw[e - 1])) {
        --e;
    }
    std::string s = raw.substr(b, e - b);
    static const char* const kTrim[] = {"\"", "'", "“", "”", "‘", "’", "。", "，",
                                        "！", "？", "、", ".",  ",",  "!",  "?",  "：",
                                        ":",  "；", ";",  "（", "）", "(",  ")"};
    bool changed = true;
    while (changed && !s.empty()) {
        changed = false;
        for (const char* t : kTrim) {
            const size_t n = strlen(t);
            if (s.size() >= n && s.compare(0, n, t) == 0) {
                s.erase(0, n);
                changed = true;
                break;
            }
            if (s.size() >= n && s.compare(s.size() - n, n, t) == 0) {
                s.erase(s.size() - n);
                changed = true;
                break;
            }
        }
        while (!s.empty() && IsAsciiSpace(s.front())) {
            s.erase(0, 1);
            changed = true;
        }
        while (!s.empty() && IsAsciiSpace(s.back())) {
            s.pop_back();
            changed = true;
        }
    }
    if (s.size() > 60) {
        size_t n = 60;
        while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) {
            --n;
        }
        s.resize(n);
    }
    return s;
}

void VoiceRecorder::StartNaming(const std::string& id) {
    if (recording_.load()) {
        return;
    }
    RecordingItem item;
    if (!GetItem(id, &item)) {
        return;
    }
    StopPlayback();

    uint32_t attempt = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        naming_attempt_++;
        attempt = naming_attempt_;
        naming_id_ = id;
        naming_text_.clear();
        naming_state_ = NameState::kListening;
        naming_start_us_ = esp_timer_get_time();
        naming_stop_us_ = 0;
    }
    ESP_LOGI(TAG, "Voice naming started for %s (attempt %u)", id.c_str(),
             static_cast<unsigned>(attempt));
    Application::GetInstance().StartVoiceNaming([this, attempt](const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (attempt != naming_attempt_) {
            return;
        }
        if (naming_state_ != NameState::kListening &&
            naming_state_ != NameState::kRecognizing) {
            return;
        }
        const std::string trimmed = TrimName(text);
        ESP_LOGI(TAG, "Voice naming result: '%s'", trimmed.c_str());
        if (trimmed.empty()) {
            naming_state_ = NameState::kFailed;
        } else {
            naming_text_ = trimmed;
            naming_state_ = NameState::kResult;
        }
    });
}

void VoiceRecorder::StopNaming() {
    bool active = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (naming_state_ == NameState::kListening) {
            naming_state_ = NameState::kRecognizing;
            naming_stop_us_ = esp_timer_get_time();
            active = true;
        }
    }
    if (active) {
        Application::GetInstance().StopVoiceNaming();
    }
}

void VoiceRecorder::CancelNaming() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        naming_attempt_++;
        naming_state_ = NameState::kIdle;
        naming_id_.clear();
        naming_text_.clear();
    }
    Application::GetInstance().CancelVoiceNaming();
}

void VoiceRecorder::RetryNaming() {
    std::string id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = naming_id_;
    }
    if (!id.empty()) {
        StartNaming(id);
    }
}

void VoiceRecorder::ConfirmNaming() {
    std::string id;
    std::string text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (naming_state_ != NameState::kResult) {
            return;
        }
        id = naming_id_;
        text = naming_text_;
    }
    if (!id.empty() && !text.empty() && Rename(id, text)) {
        std::lock_guard<std::mutex> lock(mutex_);
        naming_attempt_++;
        naming_state_ = NameState::kIdle;
        naming_id_.clear();
    } else {
        std::lock_guard<std::mutex> lock(mutex_);
        naming_state_ = NameState::kFailed;
    }
}

VoiceRecorder::NameState VoiceRecorder::NamingState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return naming_state_;
}

std::string VoiceRecorder::NamingId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return naming_id_;
}

std::string VoiceRecorder::NamingText() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return naming_text_;
}

void VoiceRecorder::Tick() {
    // Natural end of playback: feeder finished and the audio queues drained.
    if (playing_.load() && !paused_.load() && feeder_done_.load()) {
        auto& audio = Application::GetInstance().GetAudioService();
        if (audio.IsPlaybackIdle()) {
            play_pos_ms_.store(play_total_ms_.load());
            playing_.store(false);
            feeder_done_.store(false);
        }
    }

    bool auto_stop = false;
    bool auto_fail = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = esp_timer_get_time();
        if (naming_state_ == NameState::kListening && naming_start_us_ > 0 &&
            now - naming_start_us_ > 8000 * 1000) {
            auto_stop = true;
        } else if (naming_state_ == NameState::kRecognizing && naming_stop_us_ > 0 &&
                   now - naming_stop_us_ > 7000 * 1000) {
            naming_state_ = NameState::kFailed;
            naming_attempt_++;
            auto_fail = true;
        }
    }
    if (auto_stop) {
        StopNaming();
    }
    if (auto_fail) {
        Application::GetInstance().CancelVoiceNaming();
    }
}
