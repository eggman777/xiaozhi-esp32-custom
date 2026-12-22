#ifndef PHOTO_ALBUM_H
#define PHOTO_ALBUM_H

#include <cstddef>
#include <cstdint>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// Photo library for the album / desk-standee app.
//
// Photos live on the TF card under /sdcard/album (one JPEG file per photo,
// named p<id>.jpg) with an alternating two-slot index (index_a.bin /
// index_b.bin) so a power loss while saving never loses the previous library.
// Photos arrive from the Wi-Fi web page in album_upload.cc. When the library
// is empty (fresh board, no card yet) three JPEGs compiled into the firmware
// are shown so the app always has something to display.
//
// Legacy upgrade: older firmware stored up to 64 photos in the last 2 MB of
// the "assets" flash partition. If the card has no index yet but that flash
// region holds photos, they are copied to /sdcard/album once on first use
// (the flash copy is left untouched as a backup afterwards).
//
// Thread-safe: the HTTP server task and the LVGL/UI task share the singleton;
// every public method takes an internal mutex. Entry tables and the index
// blob live in PSRAM because internal SRAM is nearly exhausted.
class PhotoAlbum {
public:
    // One stored photo, also its record in the on-SD index (packed, fixed
    // size 37 bytes): keep the layout stable when changing fields.
    struct __attribute__((packed)) Entry {
        uint32_t offset;   // file id: photo blob is /sdcard/album/p<id>.jpg
        uint32_t size;     // JPEG length in bytes
        uint32_t crc;      // crc32 of the JPEG bytes (also the web cache key)
        char name[24];     // display / download name, basename only
        uint8_t flags;     // reserved (favorites etc.); 0 for now
    };

    static PhotoAlbum& GetInstance();

    // Re-reads the index from the card. Safe to call at any time.
    void Refresh();

    // Number of photos the album shows (stored entries, or the 3 demo JPEGs).
    int Count() const;
    bool UsingDemo() const;

    // Non-blocking snapshot for the UI task: succeeds only if the album mutex
    // is free right now, so a slow SD operation on the HTTP task never stalls
    // the display/touch loop. Returns false and leaves outputs alone when the
    // lock is busy.
    bool TrySnapshot(int* count, bool* demo) const;

    bool EntryName(int index, char* out, size_t cap) const;
    bool EntrySize(int index, size_t* size) const;
    bool EntryCrc(int index, uint32_t* crc) const;

    // Copies the raw JPEG of entry `index` into dst (cap bytes).
    bool ReadJpeg(int index, uint8_t* dst, size_t cap) const;

    // Decodes entry `index` to RGB565 and letterboxes it into dst, a
    // kOutW x kOutH little-endian RGB565 frame, centring the fitted image on
    // black. Returns false (and dst black) on any failure.
    bool Render(int index, uint8_t* dst) const;

    // Mutations, persisted to the card before returning. Add returns the
    // position of the new photo, or -1 on failure (no card, bad JPEG, library
    // full, write error).
    int Add(const uint8_t* jpeg, size_t len, const char* name);
    bool Remove(int index);
    bool Move(int from, int to);

    // Incremented on every successful mutation; the UI polls it to refresh.
    uint32_t Revision() const;

    static constexpr int kOutW = 240;
    static constexpr int kOutH = 240;
    static constexpr int kMaxPhotos = 1024;
    static constexpr size_t kMaxJpegBytes = 200 * 1024;

private:
    PhotoAlbum();
    ~PhotoAlbum();
    PhotoAlbum(const PhotoAlbum&) = delete;
    PhotoAlbum& operator=(const PhotoAlbum&) = delete;

    void Lock() const;
    void Unlock() const;
    bool AllocBuffersLocked();
    // Mounts/creates the card directory and loads the index (or migrates the
    // legacy flash library). Caller holds the mutex.
    bool InitStoreLocked();
    bool LoadIndexLocked();
    bool ReadIndexSlotLocked(int slot, int* count_out, uint32_t* seq_out, uint32_t* next_id_out,
                             Entry* entries_out);
    // Writes the index into the inactive slot, then flips active_slot_.
    bool WriteIndexLocked(const Entry* entries, int count, uint32_t next_id);
    // One-time copy of the old flash album (v1/v2 index) to the card.
    bool MigrateLegacyFlashLocked();
    bool ReadEntryLocked(int index, uint8_t* dst, size_t cap, size_t* out_len) const;
    static void PhotoPath(uint32_t id, char* out, size_t cap);

    mutable SemaphoreHandle_t mutex_ = nullptr;
    Entry* entries_ = nullptr;          // PSRAM, kMaxPhotos entries
    Entry* scratch_entries_ = nullptr;  // PSRAM, kMaxPhotos entries
    uint8_t* blob_buf_ = nullptr;       // PSRAM, one full index blob
    int count_ = 0;                     // stored entries (0 => showing demo photos)
    uint32_t seq_ = 0;                  // sequence number of the live index
    int active_slot_ = -1;              // index file (0/1) holding the live index
    uint32_t next_id_ = 1;              // next photo file id
    bool store_ok_ = false;
    volatile uint32_t revision_ = 0;
};

#endif  // PHOTO_ALBUM_H
