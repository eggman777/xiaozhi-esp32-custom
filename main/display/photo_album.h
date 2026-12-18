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
// Storage (index v2): the data area is 510 sectors of 4 KB; a 64-byte bitmap
// in the index records which sectors are in use. Deleting a photo clears its
// sectors immediately, so space is reusable right away and no whole-region
// compaction is needed on the normal upload path.
//
// Thread-safe: the HTTP server task and the LVGL/UI task share the singleton;
// every public method takes an internal mutex. Frame and decode buffers live
// in PSRAM because internal SRAM is nearly exhausted.
class PhotoAlbum {
public:
    // One stored photo. Also the on-flash index record (v2), hence packed and
    // fixed-size (37 bytes): keep the layout stable when changing fields.
    struct __attribute__((packed)) Entry {
        uint32_t offset;   // byte offset inside the data area (sector aligned)
        uint32_t size;     // JPEG length in bytes
        uint32_t crc;      // crc32 of the JPEG bytes (also the web cache key)
        char name[24];     // display / download name, basename only
        uint8_t flags;     // reserved (favorites etc.); 0 for now
    };

    static PhotoAlbum& GetInstance();

    // Re-reads the on-flash index. Safe to call at any time.
    void Refresh();

    // Number of photos the album shows (flash entries, or the 3 demo JPEGs).
    int Count() const;
    bool UsingDemo() const;

    // Non-blocking snapshot for the UI task: succeeds only if the album mutex
    // is free right now, so a slow flash operation on the HTTP task never
    // stalls the display/touch loop. Returns false and leaves outputs alone
    // when the lock is busy.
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
    // Data area: 2 MB - 2 index sectors = 510 sectors of 4 KB, 64-byte bitmap.
    static constexpr int kTotalSectors = 510;
    static constexpr int kBitmapBytes = (kTotalSectors + 7) / 8;

private:
    PhotoAlbum();
    ~PhotoAlbum();
    PhotoAlbum(const PhotoAlbum&) = delete;
    PhotoAlbum& operator=(const PhotoAlbum&) = delete;

    void Lock() const;
    void Unlock() const;
    bool LocatePartitionLocked();
    bool LoadIndexLocked();

    // Reads one index sector (v2, or legacy v1 which is migrated in RAM).
    // Outputs are only valid when the function returns true.
    bool ReadSlotLocked(int slot, int* count_out, uint32_t* seq_out, Entry* entries_out,
                        uint8_t* bitmap_out);

    // Writes a v2 index into the inactive slot, then flips active_slot_.
    bool WriteIndexLocked(const Entry* entries, int count, const uint8_t* bitmap);

    // Last-resort defragmentation when no contiguous run of free sectors is
    // left: packs live photos to the front. Erases in chunks so the UI keeps
    // running between chunks. Only reached under heavy fragmentation.
    bool CompactLocked();

    bool ReadEntryLocked(int index, uint8_t* dst, size_t cap, size_t* out_len) const;

    mutable SemaphoreHandle_t mutex_ = nullptr;
    const esp_partition_t* partition_ = nullptr;
    Entry entries_[kMaxPhotos];
    uint8_t bitmap_[kBitmapBytes];  // 1 bit per 4 KB sector, 1 = in use
    int count_ = 0;                 // flash entries (0 => showing the demo photos)
    uint32_t seq_ = 0;              // sequence number of the live index
    int active_slot_ = -1;          // index sector (0/1) holding the live index
    bool store_ok_ = false;
    volatile uint32_t revision_ = 0;
};

#endif  // PHOTO_ALBUM_H
