#ifndef VOICE_RECORDER_H
#define VOICE_RECORDER_H

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <esp_audio_types.h>
#include <esp_opus_enc.h>

struct RecordingItem {
    std::string id;        // file name without extension ("rec_20261218_231502")
    std::string name;      // UTF-8 display name (voice-named or default)
    uint32_t duration_ms = 0;
    uint32_t created_ts = 0;
    uint32_t frames = 0;
    uint32_t bytes = 0;
};

// Local voice recorder: Opus 16 kbps mono @ 16 kHz, stored either on the
// onboard TF card (/sdcard/rec) or, while no card is present, in a PSRAM demo
// pool that is cleared on reboot. Also owns playback feeding and the
// "voice naming" session state (ASR itself lives in Application).
class VoiceRecorder {
public:
    static VoiceRecorder& GetInstance();

    // ---- session / storage ------------------------------------------------
    // Mounts the TF card if possible (retried on every call until it works)
    // and rescans recordings.
    void BeginSession();
    std::vector<RecordingItem> Snapshot() const;
    bool GetItem(const std::string& id, RecordingItem* out) const;
    bool UsingSd() const { return using_sd_; }
    void GetStorageBytes(uint64_t* total, uint64_t* free_bytes) const;
    const char* StorageLabel() const { return using_sd_ ? "TF卡" : "临时内存"; }
    bool Rename(const std::string& id, const std::string& name);
    bool Delete(const std::string& id);

    // ---- recording --------------------------------------------------------
    bool StartRecording();
    // Stops and finalizes the current recording. On success the saved id is
    // available through LastSavedId(). Safe to call when not recording.
    bool StopRecording();
    const std::string& LastSavedId() const { return last_saved_id_; }
    bool IsRecording() const { return recording_; }
    uint32_t RecordingElapsedMs() const;
    // Maximum length for the next/current recording (0 when out of space).
    uint32_t RecordingLimitMs() const;
    // Recent input levels (0..100), oldest first, `count` values.
    void GetRecordingLevels(uint8_t* out, int count) const;

    // ---- playback ---------------------------------------------------------
    bool Play(const std::string& id);   // from the start
    void PausePlayback();
    void ResumePlayback();
    void TogglePlayback();
    void StopPlayback();
    bool IsPlaying() const { return playing_; }   // includes paused state
    bool IsPaused() const { return paused_; }
    uint32_t PlaybackPositionMs() const { return play_pos_ms_; }
    uint32_t PlaybackDurationMs() const { return play_total_ms_; }
    std::string PlayingId() const;

    // ---- voice naming -----------------------------------------------------
    enum class NameState { kIdle, kListening, kRecognizing, kResult, kFailed };
    void StartNaming(const std::string& id);
    void StopNaming();      // "说完了": ask the server for the final STT
    void CancelNaming();
    void RetryNaming();
    void ConfirmNaming();
    NameState NamingState() const;
    std::string NamingId() const;
    std::string NamingText() const;

    // Periodic housekeeping (playback end detection, naming timeouts).
    void Tick();
    // Called from Application's playback progress callback.
    void OnPlaybackProgress(uint32_t playback_id, uint32_t media_position_ms);

private:
    VoiceRecorder();
    ~VoiceRecorder();
    VoiceRecorder(const VoiceRecorder&) = delete;
    VoiceRecorder& operator=(const VoiceRecorder&) = delete;

    struct RecHeader {
        char magic[4];
        uint16_t version;
        uint16_t header_size;
        uint32_t sample_rate;
        uint16_t frame_ms;
        uint16_t reserved0;
        uint32_t duration_ms;
        uint32_t created_ts;
        uint32_t frame_count;
        uint32_t data_crc;
        uint8_t name_len;
        uint8_t reserved1[3];
        char name[64];
        uint8_t pad[28];
    };
    static_assert(sizeof(RecHeader) == 128, "recording header must be 128 bytes");

    struct MemBlob {
        std::string id;
        uint8_t* data = nullptr;
        size_t size = 0;
        size_t cap = 0;
    };

    struct FeedCtx {
        VoiceRecorder* self;
        std::string id;
        uint32_t start_frame;
        uint32_t gen;
        uint32_t playback_id;
        std::atomic<bool> ready{false};
    };

    // storage
    bool MountSd();
    void ScanStorage();
    void RefreshSdSpace();
    static bool MemReserve(MemBlob& blob, size_t need);
    static void MemFree(MemBlob& blob);
    static void FillHeader(RecHeader* hdr, uint32_t created_ts, const std::string& name);
    static void FillName(RecHeader* hdr, const std::string& name);
    static bool ValidHeader(const RecHeader& hdr);
    static std::string IdFromFile(const std::string& file_name);
    std::string SdPath(const std::string& id) const;

    // recording worker
    uint32_t ComputeRecordingLimitMs() const;
    static void RecWriterTask(void* arg);
    void RecWriterLoop();
    bool RecAppend(const uint8_t* data, size_t len);
    void OnPcmFrame(const int16_t* pcm, size_t samples);

    // playback feeder
    static void PlayFeedTask(void* arg);
    bool StartFeeder(const std::string& id, uint32_t start_frame);

    // naming helpers
    static std::string TrimName(const std::string& raw);

    mutable std::mutex mutex_;          // items_, naming state, storage info
    mutable std::mutex store_mutex_;    // guards SD filesystem / mem_files_ mutations

    // storage state
    bool using_sd_ = false;
    bool sd_mount_attempted_ = false;
    uint64_t sd_total_bytes_ = 0;
    uint64_t sd_free_bytes_ = 0;
    std::vector<RecordingItem> items_;
    std::vector<MemBlob> mem_files_;
    size_t mem_used_ = 0;
    static constexpr size_t kMemPoolMax = 1536 * 1024;

    // recording state
    std::atomic<bool> recording_{false};
    std::string rec_id_;
    std::string rec_name_;
    uint32_t rec_created_ts_ = 0;
    int64_t rec_start_us_ = 0;
    void* enc_ = nullptr;
    std::vector<uint8_t> enc_out_;
    int enc_out_size_ = 0;
    uint32_t rec_frames_ = 0;
    uint32_t rec_bytes_ = 0;
    uint32_t rec_limit_ms_ = 0;
    bool rec_io_failed_ = false;
    FILE* rec_file_ = nullptr;
    MemBlob rec_blob_;
    // PCM ring between the audio input task (producer, no heavy work) and the
    // recorder writer task (Opus encoder + file/blob writer).
    static constexpr int kPcmSlotSamples = 960;  // 60 ms @ 16 kHz
    static constexpr int kPcmRingSlots = 4;
    int16_t* pcm_ring_ = nullptr;
    std::atomic<uint32_t> pcm_w_{0};
    std::atomic<uint32_t> pcm_r_{0};
    SemaphoreHandle_t pcm_sem_ = nullptr;
    std::atomic<bool> rec_stop_{false};
    TaskHandle_t rec_task_ = nullptr;
    // The ~40 KB encoder task stack no longer fits in internal RAM (only
    // ~21 KB largest free block at runtime), so the static task uses a PSRAM
    // stack buffer (CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y).
    StaticTask_t rec_task_tcb_ = {};
    StackType_t* rec_stack_buf_ = nullptr;
    SemaphoreHandle_t rec_done_sem_ = nullptr;
    std::string last_saved_id_;
    // waveform ring (single writer: audio input task)
    static constexpr int kLevelSlots = 24;
    uint8_t levels_[kLevelSlots] = {};
    std::atomic<int> levels_w_{0};
    std::atomic<uint32_t> rec_overflow_frames_{0};

    // playback state
    std::atomic<bool> playing_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> feeder_done_{false};
    std::atomic<uint32_t> play_gen_{0};
    std::atomic<uint32_t> play_pos_ms_{0};
    std::atomic<uint32_t> play_total_ms_{0};
    std::atomic<uint32_t> play_playback_id_{0};
    std::atomic<TaskHandle_t> play_task_{nullptr};
    mutable std::mutex play_id_mutex_;
    std::string playing_id_;

    // naming state (guarded by mutex_)
    NameState naming_state_ = NameState::kIdle;
    std::string naming_id_;
    std::string naming_text_;
    int64_t naming_start_us_ = 0;
    int64_t naming_stop_us_ = 0;
    uint32_t naming_attempt_ = 0;
};

#endif  // VOICE_RECORDER_H
