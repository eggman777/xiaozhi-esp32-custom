#ifndef PHOTO_ALBUM_H
#define PHOTO_ALBUM_H

#include <cstddef>
#include <cstdint>

#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// Photo library for the album / desk-standee app (M2: no SD card).
//
// Uploaded JPEGs live in the last 2 MB of the 8 MB "assets" flash partition
// (the assets pack maps only its first ~4 MB; the layout is documented in
// photo_album.cc). Photos arrive from the Wi-Fi web page in album_upload.cc.
// When the library is empty (fresh board) three JPEGs compiled into the
// firmware are shown so the app always has something to display.
//
// Thread-safe: the HTTP server task and the LVGL/UI task share the singleton;
// every public method takes an internal mutex. Frame and decode buffers live
// in PSRAM because internal SRAM is nearly exhausted.
class PhotoAlbum {
public:
    // One stored photo. Also the on-flash index record, hence packed and
    // fixed-size (36 bytes): keep the layout stable when changing fields.
    struct __attribute__((packed)) Entry {
        uint32_t offset;   // byte offset inside the data area (sector aligned)
        uint32_t size;     // JPEG length in bytes
        uint32_t crc;      // crc32 of the JPEG bytes
        char name[24];     // display / download name, basename only
    };

    static PhotoAlbum& GetInstance();

    // Re-reads the on-flash index. Safe to call at any time.
    void Refresh();

    // Number of photos the album shows (flash entries, or the 3 demo JPEGs).
    int Count() const;
    bool UsingDemo() const;

    bool EntryName(int index, char* out, size_t cap) const;
    bool EntrySize(int index, size_t* size) const;

    // Copies the raw JPEG of entry `index` into dst (cap bytes).
    bool ReadJpeg(int index, uint8_t* dst, size_t cap) const;

    // Decodes entry `index` to RGB565 and letterboxes it into dst, a
    // kOutW x kOutH little-endian RGB565 frame, centring the fitted image on
    // black. Returns false (and dst black) on any failure.
    bool Render(int index, uint8_t* dst) const;

    // Mutations, persisted to flash before returning. Add returns the position
    // of the new photo, or -1 on failure (bad JPEG, library full, flash error).
    int Add(const uint8_t* jpeg, size_t len, const char* name);
    bool Remove(int index);
    bool Move(int from, int to);

    // Incremented on every successful mutation; the UI polls it to refresh.
    uint32_t Revision() const;

    static constexpr int kOutW = 240;
    static constexpr int kOutH = 240;
    static constexpr int kMaxPhotos = 64;
    static constexpr size_t kMaxJpegBytes = 200 * 1024;

private:
    PhotoAlbum();
    ~PhotoAlbum();
    PhotoAlbum(const PhotoAlbum&) = delete;
    PhotoAlbum& operator=(const PhotoAlbum&) = delete;

    void Lock() const;
    void Unlock() const;
    bool LocatePartitionLocked();
    bool LoadIndexLocked();
    bool ReadSlotLocked(int slot, struct IndexHeader* hdr, Entry* out_entries,
                        int* count_out, uint32_t* used_out);
    bool WriteIndexLocked(const Entry* entries, int count, uint32_t data_used);
    bool CompactLocked();
    bool ReadEntryLocked(int index, uint8_t* dst, size_t cap, size_t* out_len) const;

    mutable SemaphoreHandle_t mutex_ = nullptr;
    const esp_partition_t* partition_ = nullptr;
    Entry entries_[kMaxPhotos];
    int count_ = 0;           // flash entries (0 => showing the demo photos)
    uint32_t seq_ = 0;        // sequence number of the live index
    uint32_t data_used_ = 0;  // bytes used in the data area (sector aligned)
    int active_slot_ = -1;    // index sector (0/1) holding the live index
    bool store_ok_ = false;
    volatile uint32_t revision_ = 0;
};

#endif  // PHOTO_ALBUM_H
