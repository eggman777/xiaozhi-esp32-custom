#ifndef PHOTO_ALBUM_H
#define PHOTO_ALBUM_H

#include <cstddef>
#include <cstdint>

// Photo library for the album / desk-standee app.
//
// Prepared JPEGs (square, ideally 480x480; anything else is letterboxed) live
// on the board's microSD card under /sdcard/photos. When the card is missing or
// holds no usable photos, a small set of JPEGs compiled into the firmware is
// used instead, so the app always has something to show.
//
// All calls run on the LVGL/UI task (no locking of its own). Frame and decode
// buffers come from PSRAM because internal SRAM is nearly exhausted.
class PhotoAlbum {
public:
    static PhotoAlbum& GetInstance();

    // Mounts the card on first use and rebuilds the entry list from
    // /sdcard/photos. Falls back to the built-in demo set when the card is
    // absent or empty. Safe to call every time the app is opened; logs the
    // outcome.
    void Refresh();

    int Count() const { return count_; }
    bool UsingDemo() const { return using_demo_; }
    const char* EntryName(int index) const;

    // Decodes entry `index` to RGB565 and letterboxes it into dst, a
    // kOutW x kOutH little-endian RGB565 frame (stride kOutW * 2), centring the
    // fitted image on black. Returns false (and dst black) on any failure.
    bool Render(int index, uint8_t* dst) const;

    static constexpr int kOutW = 240;
    static constexpr int kOutH = 240;

private:
    PhotoAlbum() = default;
    PhotoAlbum(const PhotoAlbum&) = delete;
    PhotoAlbum& operator=(const PhotoAlbum&) = delete;

    static constexpr int kMaxPhotos = 200;
    // A prepared photo (<= 480x480) is a few tens of KB; cap pathological files
    // so a stray multi-megabyte camera JPEG cannot exhaust the small PSRAM pool.
    static constexpr size_t kMaxJpegBytes = 320 * 1024;

    struct Entry {
        char path[96];   // full VFS path on the card (empty for demo entries)
        uint8_t demo;    // index into the built-in demo table
    };

    bool EnsureMounted();
    void ScanCard();
    void LoadDemo();
    static void* AllocPsram(size_t bytes);

    Entry* entries_ = nullptr;
    int count_ = 0;
    bool using_demo_ = false;
    bool mounted_ = false;
};

#endif  // PHOTO_ALBUM_H
