#include "photo_album.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_rom_crc.h>
#include <esp_timer.h>
#include <freertos/task.h>

#include "jpeg_to_image.h"

#define TAG "PhotoAlbum"

// Built-in demo photos (240x240 JPEG arrays in main/assets/photos, generated
// by _gen_album_samples.py). Shown while the uploaded library is empty.
extern "C" {
extern const uint8_t album_demo_01_jpg[];
extern const size_t album_demo_01_jpg_len;
extern const uint8_t album_demo_02_jpg[];
extern const size_t album_demo_02_jpg_len;
extern const uint8_t album_demo_03_jpg[];
extern const size_t album_demo_03_jpg_len;
}

namespace {

// ---- On-flash layout ------------------------------------------------------
//
// The 8 MB "assets" partition holds the mmap'ed assets pack from offset 0
// (~3.9 MB in this build) followed by erased flash. The album owns the LAST
// 2 MB of that partition:
//
//   0x000000 .. 0x000FFF   index slot A (4 KB sector)
//   0x001000 .. 0x001FFF   index slot B (4 KB sector)
//   0x002000 .. 0x1FFFFF   data area: 510 sectors of 4 KB; JPEG blobs are
//                          stored in whole sectors at any free position, the
//                          index bitmap says which sectors are in use.
//
// Index v2 (this file): magic, version 2, count, seq, crc, 64-byte sector
// bitmap, then `count` Entry records (37 bytes each). Deleting a photo clears
// its bitmap bits immediately, so freed space is reusable on the next upload.
//
// Index v1 (older firmware): magic, version 1, count, seq, data_used, crc,
// then 36-byte records (no flags). Still readable: entries are loaded and the
// bitmap is rebuilt from their offsets; the next mutation rewrites v2.
//
// The two index sectors are written alternately (higher seq wins) so a power
// loss while saving leaves the previous index intact. Each entry keeps its own
// CRC; the index CRC covers header (bitmap included) + entry table. Because
// the region starts at 6 MB, an assets download (<= ~4 MB) never erases it; if
// a future assets pack ever reaches into it, the magic/CRC check reports an
// empty library instead of decoding garbage.
constexpr const char* kAssetsLabel = "assets";
constexpr size_t kRegionOffset = 6u * 1024u * 1024u;
constexpr size_t kRegionSize = 2u * 1024u * 1024u;
constexpr size_t kSectorSize = 4096;
constexpr size_t kDataAreaOffset = 2 * kSectorSize;
constexpr size_t kDataAreaSize = kRegionSize - kDataAreaOffset;
constexpr int kTotalSectors = static_cast<int>(kDataAreaSize / kSectorSize);
constexpr int kBitmapBytes = PhotoAlbum::kBitmapBytes;
constexpr uint32_t kIndexMagic = 0x4D424C41;  // "ALBM" little-endian
constexpr uint16_t kIndexVersionV2 = 2;
constexpr uint16_t kIndexVersionV1 = 1;
constexpr size_t kEntrySize = sizeof(PhotoAlbum::Entry);  // 37
constexpr size_t kEntrySizeV1 = 36;                       // offset,size,crc,name[24]

static_assert(PhotoAlbum::kTotalSectors == kTotalSectors, "sector count mismatch");
static_assert(kEntrySize == 37, "on-flash entry layout changed");
static_assert(kBitmapBytes == 64, "bitmap must cover 510 sectors");

struct __attribute__((packed)) IndexHeaderV2 {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t seq;
    uint32_t crc;
    uint8_t bitmap[kBitmapBytes];
};

struct __attribute__((packed)) IndexHeaderV1 {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t seq;
    uint32_t data_used;
    uint32_t crc;
};

struct __attribute__((packed)) EntryV1 {
    uint32_t offset;
    uint32_t size;
    uint32_t crc;
    char name[24];
};

static_assert(sizeof(IndexHeaderV2) == 80, "v2 header layout changed");
static_assert(sizeof(IndexHeaderV1) == 20, "v1 header layout changed");
static_assert(sizeof(EntryV1) == kEntrySizeV1, "v1 entry layout changed");

constexpr size_t kIndexBlobMax = sizeof(IndexHeaderV2) + static_cast<size_t>(PhotoAlbum::kMaxPhotos) * kEntrySize;

// Shared scratch buffers, only touched while the album mutex is held.
uint8_t s_index_buf[kIndexBlobMax];
PhotoAlbum::Entry s_entries_scratch[PhotoAlbum::kMaxPhotos];
uint8_t s_bitmap_scratch[kBitmapBytes];

// Compaction scratch (also mutex-protected).
PhotoAlbum::Entry s_compact_entries[PhotoAlbum::kMaxPhotos];
uint8_t s_compact_bitmap[kBitmapBytes];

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

inline int SectorCount(size_t bytes) {
    return static_cast<int>((bytes + kSectorSize - 1) / kSectorSize);
}

inline uint32_t Crc32(uint32_t seed, const void* data, size_t len) {
    return esp_rom_crc32_le(seed, static_cast<const uint8_t*>(data),
                            static_cast<uint32_t>(len));
}

uint32_t IndexCrcV2(const IndexHeaderV2& header, const PhotoAlbum::Entry* entries, int count) {
    IndexHeaderV2 tmp = header;
    tmp.crc = 0;
    uint32_t c = Crc32(0, &tmp, sizeof(tmp));
    if (count > 0 && entries != nullptr) {
        c = Crc32(c, entries, static_cast<size_t>(count) * kEntrySize);
    }
    return c;
}

uint32_t IndexCrcV1(const IndexHeaderV1& header, const EntryV1* entries, int count) {
    IndexHeaderV1 tmp = header;
    tmp.crc = 0;
    uint32_t c = Crc32(0, &tmp, sizeof(tmp));
    if (count > 0 && entries != nullptr) {
        c = Crc32(c, entries, static_cast<size_t>(count) * kEntrySizeV1);
    }
    return c;
}

inline bool BitTest(const uint8_t* bm, int sector) {
    return (bm[sector >> 3] >> (sector & 7)) & 1;
}

inline void BitSet(uint8_t* bm, int sector, bool on) {
    const uint8_t mask = static_cast<uint8_t>(1u << (sector & 7));
    if (on) {
        bm[sector >> 3] |= mask;
    } else {
        bm[sector >> 3] &= static_cast<uint8_t>(~mask);
    }
}

void MarkRange(uint8_t* bm, int start, int sectors, bool used) {
    for (int s = start; s < start + sectors; ++s) {
        if (s >= 0 && s < kTotalSectors) {
            BitSet(bm, s, used);
        }
    }
}

bool RangeAllSet(const uint8_t* bm, int start, int sectors) {
    if (start < 0 || sectors <= 0 || start + sectors > kTotalSectors) {
        return false;
    }
    for (int s = start; s < start + sectors; ++s) {
        if (!BitTest(bm, s)) {
            return false;
        }
    }
    return true;
}

int CountUsedSectors(const uint8_t* bm) {
    int used = 0;
    for (int s = 0; s < kTotalSectors; ++s) {
        if (BitTest(bm, s)) {
            ++used;
        }
    }
    return used;
}

// First-fit search for `need` consecutive free sectors; -1 when fragmented.
int FindFreeRun(const uint8_t* bm, int need) {
    int run = 0;
    int start = -1;
    for (int s = 0; s < kTotalSectors; ++s) {
        if (!BitTest(bm, s)) {
            if (run == 0) {
                start = s;
            }
            if (++run >= need) {
                return start;
            }
        } else {
            run = 0;
        }
    }
    return -1;
}

void SanitizeName(const char* in, char* out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return;
    }
    const char* base = (in != nullptr) ? in : "";
    for (const char* p = base; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    size_t n = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(base);
         *p != '\0' && n + 1 < cap; ++p) {
        const unsigned char c = *p;
        if (c < 0x20 || c == 0x7F) {
            continue;
        }
        if (c == '"' || c == '\'' || c == '?' || c == '#' || c == '%' || c == '<' ||
            c == '>' || c == '&') {
            continue;
        }
        out[n++] = static_cast<char>(c);
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '.')) {
        --n;
    }
    // Avoid leaving a truncated UTF-8 sequence at the end of the name.
    if (n > 0) {
        size_t cut = n;
        while (cut > 0 && (static_cast<unsigned char>(out[cut - 1]) & 0xC0) == 0x80) {
            --cut;
        }
        if (cut > 0 && (static_cast<unsigned char>(out[cut - 1]) & 0xC0) == 0xC0) {
            const unsigned char lead = static_cast<unsigned char>(out[cut - 1]);
            const size_t need = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : 2;
            if (cut - 1 + need > n) {
                n = cut - 1;
            }
        }
    }
    if (n == 0) {
        snprintf(out, cap, "photo.jpg");
        return;
    }
    out[n] = '\0';
}

// Validates the common fields of a v2 entry and returns its sector span.
bool EntrySpan(const PhotoAlbum::Entry& e, int* start_out, int* sectors_out) {
    if (e.size == 0 || e.size > PhotoAlbum::kMaxJpegBytes || (e.offset % kSectorSize) != 0) {
        return false;
    }
    const int start = static_cast<int>(e.offset / kSectorSize);
    const int n = SectorCount(e.size);
    if (start < 0 || n <= 0 || start + n > kTotalSectors) {
        return false;
    }
    *start_out = start;
    *sectors_out = n;
    return true;
}

}  // namespace

PhotoAlbum& PhotoAlbum::GetInstance() {
    static PhotoAlbum instance;
    return instance;
}

PhotoAlbum::PhotoAlbum() {
    mutex_ = xSemaphoreCreateMutex();
    memset(bitmap_, 0, sizeof(bitmap_));
    memset(entries_, 0, sizeof(entries_));
    Lock();
    if (LocatePartitionLocked()) {
        store_ok_ = LoadIndexLocked();
    } else {
        store_ok_ = false;
    }
    Unlock();
    ESP_LOGI(TAG, "store %s: %d photo(s), %d/%d sectors used", store_ok_ ? "ready" : "unavailable",
             count_, CountUsedSectors(bitmap_), kTotalSectors);
}

PhotoAlbum::~PhotoAlbum() {
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

void PhotoAlbum::Lock() const {
    if (mutex_ != nullptr) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
    }
}

void PhotoAlbum::Unlock() const {
    if (mutex_ != nullptr) {
        xSemaphoreGive(mutex_);
    }
}

bool PhotoAlbum::LocatePartitionLocked() {
    if (partition_ != nullptr) {
        return true;
    }
    partition_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                          ESP_PARTITION_SUBTYPE_DATA_SPIFFS, kAssetsLabel);
    if (partition_ == nullptr) {
        ESP_LOGW(TAG, "assets partition not found; album uses demo photos only");
        return false;
    }
    if (partition_->size < kRegionOffset + kRegionSize) {
        ESP_LOGW(TAG, "assets partition (%lu bytes) too small for the album region",
                 static_cast<unsigned long>(partition_->size));
        partition_ = nullptr;
        return false;
    }
    return true;
}

bool PhotoAlbum::ReadSlotLocked(int slot, int* count_out, uint32_t* seq_out,
                                Entry* entries_out, uint8_t* bitmap_out) {
    const size_t off = kRegionOffset + static_cast<size_t>(slot) * kSectorSize;
    if (esp_partition_read(partition_, off, s_index_buf, sizeof(IndexHeaderV2)) != ESP_OK) {
        return false;
    }
    uint32_t magic = 0;
    uint16_t version = 0;
    memcpy(&magic, s_index_buf, sizeof(magic));
    memcpy(&version, s_index_buf + offsetof(IndexHeaderV2, version), sizeof(version));
    if (magic != kIndexMagic) {
        return false;
    }

    if (version == kIndexVersionV2) {
        if (esp_partition_read(partition_, off, s_index_buf, kIndexBlobMax) != ESP_OK) {
            return false;
        }
        IndexHeaderV2 h = {};
        memcpy(&h, s_index_buf, sizeof(h));
        if (h.count > kMaxPhotos) {
            return false;
        }
        // Bits beyond the data area (sectors 510, 511) must be clear.
        if ((h.bitmap[kBitmapBytes - 1] & 0xC0) != 0) {
            return false;
        }
        const int count = static_cast<int>(h.count);
        memcpy(entries_out, s_index_buf + sizeof(IndexHeaderV2), static_cast<size_t>(count) * kEntrySize);
        if (IndexCrcV2(h, entries_out, count) != h.crc) {
            return false;
        }
        int sum = 0;
        for (int i = 0; i < count; ++i) {
            int start = 0;
            int n = 0;
            if (!EntrySpan(entries_out[i], &start, &n) || !RangeAllSet(h.bitmap, start, n)) {
                return false;
            }
            sum += n;
        }
        // No overlaps: every used sector belongs to exactly one entry.
        if (sum != CountUsedSectors(h.bitmap)) {
            return false;
        }
        memcpy(bitmap_out, h.bitmap, kBitmapBytes);
        *count_out = count;
        *seq_out = h.seq;
        return true;
    }

    if (version == kIndexVersionV1) {
        IndexHeaderV1 h = {};
        if (esp_partition_read(partition_, off, &h, sizeof(h)) != ESP_OK) {
            return false;
        }
        if (h.count > kMaxPhotos || h.data_used > kDataAreaSize ||
            (h.data_used % kSectorSize) != 0) {
            return false;
        }
        const int count = static_cast<int>(h.count);
        if (count > 0) {
            const size_t entries_bytes = static_cast<size_t>(count) * kEntrySizeV1;
            if (entries_bytes > kIndexBlobMax) {
                return false;
            }
            if (esp_partition_read(partition_, off + sizeof(IndexHeaderV1), s_index_buf,
                                   entries_bytes) != ESP_OK) {
                return false;
            }
            const EntryV1* on_flash = reinterpret_cast<const EntryV1*>(s_index_buf);
            if (IndexCrcV1(h, on_flash, count) != h.crc) {
                return false;
            }
        }
        memset(bitmap_out, 0, kBitmapBytes);
        const int used_limit = static_cast<int>(h.data_used / kSectorSize);
        for (int i = 0; i < count; ++i) {
            EntryV1 ev = {};
            memcpy(&ev, s_index_buf + static_cast<size_t>(i) * kEntrySizeV1, sizeof(ev));
            Entry e = {};
            e.offset = ev.offset;
            e.size = ev.size;
            e.crc = ev.crc;
            memcpy(e.name, ev.name, sizeof(e.name));
            e.flags = 0;
            int start = 0;
            int n = 0;
            if (!EntrySpan(e, &start, &n) || start + n > used_limit) {
                return false;
            }
            // v1 could not overlap, but be strict while rebuilding the map.
            for (int s = start; s < start + n; ++s) {
                if (BitTest(bitmap_out, s)) {
                    return false;
                }
                BitSet(bitmap_out, s, true);
            }
            entries_out[i] = e;
        }
        *count_out = count;
        *seq_out = h.seq;
        return true;
    }

    return false;
}

bool PhotoAlbum::LoadIndexLocked() {
    int c0 = 0;
    int c1 = 0;
    uint32_t s0 = 0;
    uint32_t s1 = 0;
    // Slot 0 parses straight into the live arrays; slot 1 into scratch.
    const bool ok0 = ReadSlotLocked(0, &c0, &s0, entries_, bitmap_);
    const bool ok1 = ReadSlotLocked(1, &c1, &s1, s_entries_scratch, s_bitmap_scratch);
    if (!ok0 && !ok1) {
        count_ = 0;
        seq_ = 0;
        active_slot_ = -1;
        memset(bitmap_, 0, sizeof(bitmap_));
        return true;
    }
    if (ok1 && (!ok0 || s1 > s0)) {
        memcpy(entries_, s_entries_scratch, static_cast<size_t>(c1) * sizeof(Entry));
        memcpy(bitmap_, s_bitmap_scratch, kBitmapBytes);
        count_ = c1;
        seq_ = s1;
        active_slot_ = 1;
    } else {
        count_ = c0;
        seq_ = s0;
        active_slot_ = 0;
    }
    return true;
}

bool PhotoAlbum::WriteIndexLocked(const Entry* entries, int count, const uint8_t* bitmap) {
    if (!store_ok_ || partition_ == nullptr || count < 0 || count > kMaxPhotos || bitmap == nullptr) {
        return false;
    }
    IndexHeaderV2 h = {};
    h.magic = kIndexMagic;
    h.version = kIndexVersionV2;
    h.count = static_cast<uint16_t>(count);
    h.seq = seq_ + 1;
    memcpy(h.bitmap, bitmap, kBitmapBytes);
    h.crc = IndexCrcV2(h, entries, count);
    memcpy(s_index_buf, &h, sizeof(h));
    if (count > 0) {
        memcpy(s_index_buf + sizeof(h), entries, static_cast<size_t>(count) * kEntrySize);
    }

    // Alternate sectors so the previously saved index stays intact until the
    // new one is fully written.
    const int target = (active_slot_ == 0) ? 1 : 0;
    const size_t off = kRegionOffset + static_cast<size_t>(target) * kSectorSize;
    const size_t blob_len = sizeof(h) + static_cast<size_t>(count) * kEntrySize;
    esp_err_t err = esp_partition_erase_range(partition_, off, kSectorSize);
    if (err == ESP_OK) {
        err = esp_partition_write(partition_, off, s_index_buf, blob_len);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "index write failed: %s", esp_err_to_name(err));
        return false;
    }
    seq_ = h.seq;
    active_slot_ = target;
    return true;
}

// Erases a flash range in 64 KB pieces, yielding between pieces so the UI and
// Wi-Fi tasks still get CPU time during a defragmentation pass.
static bool EraseChunked(const esp_partition_t* part, size_t flash_off, size_t len) {
    constexpr size_t kChunk = 64 * 1024;
    for (size_t done = 0; done < len; done += kChunk) {
        const size_t n = (len - done < kChunk) ? (len - done) : kChunk;
        if (esp_partition_erase_range(part, flash_off + done, n) != ESP_OK) {
            return false;
        }
        vTaskDelay(1);
    }
    return true;
}

bool PhotoAlbum::CompactLocked() {
    if (count_ == 0) {
        uint8_t empty[kBitmapBytes];
        memset(empty, 0, sizeof(empty));
        return WriteIndexLocked(entries_, 0, empty);
    }
    int total_sectors = 0;
    for (int i = 0; i < count_; ++i) {
        total_sectors += SectorCount(entries_[i].size);
    }
    if (total_sectors > kTotalSectors) {
        return false;
    }
    const size_t total_bytes = static_cast<size_t>(total_sectors) * kSectorSize;
    uint8_t* tmp = static_cast<uint8_t*>(
        heap_caps_malloc(total_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (tmp == nullptr) {
        ESP_LOGE(TAG, "compact: no PSRAM for %u bytes", static_cast<unsigned>(total_bytes));
        return false;
    }

    // Read every live blob into PSRAM first: the data area is erased before it
    // is rewritten, so in-place shuffling would need sector games we don't want.
    memset(s_compact_bitmap, 0, sizeof(s_compact_bitmap));
    size_t pos = 0;
    bool ok = true;
    for (int i = 0; i < count_ && ok; ++i) {
        const Entry& old = entries_[i];
        if (esp_partition_read(partition_, kRegionOffset + kDataAreaOffset + old.offset,
                               tmp + pos, old.size) != ESP_OK) {
            ok = false;
            break;
        }
        s_compact_entries[i] = old;
        s_compact_entries[i].offset = static_cast<uint32_t>(pos);
        const int n = SectorCount(old.size);
        MarkRange(s_compact_bitmap, static_cast<int>(pos / kSectorSize), n, true);
        pos += static_cast<size_t>(n) * kSectorSize;
    }
    const int64_t t0 = esp_timer_get_time();
    if (ok) {
        ok = EraseChunked(partition_, kRegionOffset + kDataAreaOffset, total_bytes);
    }
    for (int i = 0; i < count_ && ok; ++i) {
        const Entry& e = s_compact_entries[i];
        if (esp_partition_write(partition_, kRegionOffset + kDataAreaOffset + e.offset,
                                tmp + e.offset, e.size) != ESP_OK) {
            ok = false;
        }
    }
    heap_caps_free(tmp);

    if (ok) {
        ok = WriteIndexLocked(s_compact_entries, count_, s_compact_bitmap);
    }
    if (!ok) {
        // The data area no longer matches the old index. Drop to an empty index
        // so the album falls back to the demo photos instead of decoding
        // damaged blobs; the next upload starts from a clean slate.
        ESP_LOGE(TAG, "compact failed; resetting library index");
        uint8_t empty[kBitmapBytes];
        memset(empty, 0, sizeof(empty));
        if (WriteIndexLocked(entries_, 0, empty)) {
            count_ = 0;
            memset(bitmap_, 0, sizeof(bitmap_));
            revision_ = revision_ + 1;
        }
        return false;
    }
    memcpy(entries_, s_compact_entries, static_cast<size_t>(count_) * sizeof(Entry));
    memcpy(bitmap_, s_compact_bitmap, kBitmapBytes);
    ESP_LOGI(TAG, "compacted %d photo(s) into %u bytes in %lld ms", count_,
             static_cast<unsigned>(total_bytes),
             static_cast<long long>((esp_timer_get_time() - t0) / 1000));
    return true;
}

void PhotoAlbum::Refresh() {
    Lock();
    if (store_ok_) {
        if (!LoadIndexLocked()) {
            count_ = 0;
            memset(bitmap_, 0, sizeof(bitmap_));
        }
    }
    Unlock();
}

int PhotoAlbum::Count() const {
    Lock();
    const int n = (count_ > 0) ? count_ : kDemoCount;
    Unlock();
    return n;
}

bool PhotoAlbum::UsingDemo() const {
    Lock();
    const bool demo = (count_ == 0);
    Unlock();
    return demo;
}

bool PhotoAlbum::TrySnapshot(int* count, bool* demo) const {
    if (mutex_ == nullptr) {
        return false;
    }
    if (xSemaphoreTake(mutex_, 0) != pdTRUE) {
        return false;
    }
    if (count != nullptr) {
        *count = (count_ > 0) ? count_ : kDemoCount;
    }
    if (demo != nullptr) {
        *demo = (count_ == 0);
    }
    xSemaphoreGive(mutex_);
    return true;
}

uint32_t PhotoAlbum::Revision() const {
    return revision_;
}

bool PhotoAlbum::EntryName(int index, char* out, size_t cap) const {
    if (out == nullptr || cap == 0) {
        return false;
    }
    Lock();
    bool ok = false;
    if (count_ == 0) {
        if (index >= 0 && index < kDemoCount) {
            snprintf(out, cap, "demo_%d.jpg", index + 1);
            ok = true;
        }
    } else if (index >= 0 && index < count_) {
        snprintf(out, cap, "%s", entries_[index].name);
        ok = true;
    }
    Unlock();
    return ok;
}

bool PhotoAlbum::EntrySize(int index, size_t* size) const {
    if (size == nullptr) {
        return false;
    }
    Lock();
    bool ok = false;
    if (count_ == 0) {
        if (index >= 0 && index < kDemoCount) {
            *size = *kDemoBlobs[index].size;
            ok = true;
        }
    } else if (index >= 0 && index < count_) {
        *size = entries_[index].size;
        ok = true;
    }
    Unlock();
    return ok;
}

bool PhotoAlbum::EntryCrc(int index, uint32_t* crc) const {
    if (crc == nullptr) {
        return false;
    }
    Lock();
    bool ok = false;
    if (count_ == 0) {
        if (index >= 0 && index < kDemoCount) {
            *crc = 0;
            ok = true;
        }
    } else if (index >= 0 && index < count_) {
        *crc = entries_[index].crc;
        ok = true;
    }
    Unlock();
    return ok;
}

bool PhotoAlbum::ReadEntryLocked(int index, uint8_t* dst, size_t cap, size_t* out_len) const {
    if (dst == nullptr || out_len == nullptr) {
        return false;
    }
    if (count_ == 0) {
        if (index < 0 || index >= kDemoCount) {
            return false;
        }
        const size_t len = *kDemoBlobs[index].size;
        if (cap < len) {
            return false;
        }
        memcpy(dst, kDemoBlobs[index].data, len);
        *out_len = len;
        return true;
    }
    if (index < 0 || index >= count_) {
        return false;
    }
    const Entry& e = entries_[index];
    if (cap < e.size) {
        return false;
    }
    const size_t flash_off = kRegionOffset + kDataAreaOffset + e.offset;
    if (esp_partition_read(partition_, flash_off, dst, e.size) != ESP_OK) {
        ESP_LOGW(TAG, "flash read failed: %s", e.name);
        return false;
    }
    if (Crc32(0, dst, e.size) != e.crc) {
        ESP_LOGW(TAG, "crc mismatch: %s", e.name);
        return false;
    }
    *out_len = e.size;
    return true;
}

bool PhotoAlbum::ReadJpeg(int index, uint8_t* dst, size_t cap) const {
    Lock();
    size_t len = 0;
    const bool ok = ReadEntryLocked(index, dst, cap, &len);
    Unlock();
    return ok;
}

bool PhotoAlbum::Render(int index, uint8_t* dst) const {
    if (dst == nullptr) {
        return false;
    }
    constexpr size_t kOutBytes = static_cast<size_t>(kOutW) * kOutH * 2;
    memset(dst, 0, kOutBytes);

    Lock();
    char label[40];
    const int total = (count_ > 0) ? count_ : kDemoCount;
    const uint8_t* data = nullptr;
    size_t len = 0;
    uint8_t* file_buf = nullptr;
    bool ok = false;

    if (count_ == 0) {
        if (index >= 0 && index < kDemoCount) {
            data = kDemoBlobs[index].data;
            len = *kDemoBlobs[index].size;
            snprintf(label, sizeof(label), "demo_%d.jpg", index + 1);
            ok = true;
        }
    } else if (index >= 0 && index < count_) {
        const Entry& e = entries_[index];
        snprintf(label, sizeof(label), "%s", e.name);
        file_buf = static_cast<uint8_t*>(heap_caps_malloc(e.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (file_buf == nullptr) {
            ESP_LOGW(TAG, "no PSRAM for %u-byte photo", static_cast<unsigned>(e.size));
        } else {
            const size_t flash_off = kRegionOffset + kDataAreaOffset + e.offset;
            if (esp_partition_read(partition_, flash_off, file_buf, e.size) == ESP_OK &&
                Crc32(0, file_buf, e.size) == e.crc) {
                data = file_buf;
                len = e.size;
                ok = true;
            } else {
                ESP_LOGW(TAG, "bad photo data: %s", label);
            }
        }
    }

    if (!ok) {
        if (file_buf != nullptr) {
            heap_caps_free(file_buf);
        }
        Unlock();
        return false;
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
    Unlock();

    if (err != ESP_OK || out == nullptr || w == 0 || h == 0 || w > static_cast<size_t>(kOutW) ||
        h > static_cast<size_t>(kOutH) || stride < w * 2) {
        ESP_LOGW(TAG, "decode failed: %s (%s, %ux%u)", label, esp_err_to_name(err),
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

    ESP_LOGI(TAG, "show %d/%d %s (%ux%u -> %dx%d) in %lld ms", index + 1, total, label,
             static_cast<unsigned>(w), static_cast<unsigned>(h), static_cast<unsigned>(w),
             static_cast<unsigned>(h), static_cast<long long>((esp_timer_get_time() - t0) / 1000));
    return true;
}

int PhotoAlbum::Add(const uint8_t* jpeg, size_t len, const char* name) {
    if (jpeg == nullptr || len < 4 || len > kMaxJpegBytes) {
        return -1;
    }
    if (jpeg[0] != 0xFF || jpeg[1] != 0xD8) {
        ESP_LOGW(TAG, "rejecting non-JPEG upload (%u bytes)", static_cast<unsigned>(len));
        return -1;
    }
    const int need = SectorCount(len);

    Lock();
    if (!store_ok_) {
        Unlock();
        return -1;
    }
    if (count_ >= kMaxPhotos) {
        ESP_LOGW(TAG, "library full (%d photos)", kMaxPhotos);
        Unlock();
        return -1;
    }

    int start = FindFreeRun(bitmap_, need);
    if (start < 0) {
        // Only heavily fragmented libraries get here: pack live photos to the
        // front once, then the tail is one big free run again.
        if (!CompactLocked()) {
            Unlock();
            return -1;
        }
        start = FindFreeRun(bitmap_, need);
        if (start < 0) {
            ESP_LOGW(TAG, "no room for a %u-byte photo (%d sectors)", static_cast<unsigned>(len),
                     need);
            Unlock();
            return -1;
        }
    }

    const uint32_t offset = static_cast<uint32_t>(start) * kSectorSize;
    const size_t flash_off = kRegionOffset + kDataAreaOffset + offset;
    esp_err_t err = esp_partition_erase_range(partition_, flash_off,
                                              static_cast<size_t>(need) * kSectorSize);
    if (err == ESP_OK) {
        err = esp_partition_write(partition_, flash_off, jpeg, len);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "photo write failed: %s", esp_err_to_name(err));
        Unlock();
        return -1;
    }

    Entry e = {};
    e.offset = offset;
    e.size = static_cast<uint32_t>(len);
    e.crc = Crc32(0, jpeg, len);
    e.flags = 0;
    SanitizeName(name, e.name, sizeof(e.name));
    char label[sizeof(e.name)];
    snprintf(label, sizeof(label), "%s", e.name);

    entries_[count_] = e;
    uint8_t new_bm[kBitmapBytes];
    memcpy(new_bm, bitmap_, kBitmapBytes);
    MarkRange(new_bm, start, need, true);
    if (!WriteIndexLocked(entries_, count_ + 1, new_bm)) {
        entries_[count_] = Entry{};
        Unlock();
        return -1;
    }
    memcpy(bitmap_, new_bm, kBitmapBytes);
    count_ += 1;
    revision_ = revision_ + 1;
    const int pos = count_ - 1;
    const int used = CountUsedSectors(bitmap_);
    Unlock();

    ESP_LOGI(TAG, "added photo %d/%d: %s (%u bytes, %d sector(s) at %d, %d/%d used)", pos + 1,
             kMaxPhotos, label, static_cast<unsigned>(len), need, start, used, kTotalSectors);
    return pos;
}

bool PhotoAlbum::Remove(int index) {
    Lock();
    if (!store_ok_ || count_ == 0 || index < 0 || index >= count_) {
        Unlock();
        return false;
    }
    const Entry removed = entries_[index];
    const int start = static_cast<int>(removed.offset / kSectorSize);
    const int n = SectorCount(removed.size);
    uint8_t new_bm[kBitmapBytes];
    memcpy(new_bm, bitmap_, kBitmapBytes);
    MarkRange(new_bm, start, n, false);

    memcpy(s_entries_scratch, entries_, static_cast<size_t>(count_) * sizeof(Entry));
    for (int i = index; i + 1 < count_; ++i) {
        entries_[i] = entries_[i + 1];
    }
    if (!WriteIndexLocked(entries_, count_ - 1, new_bm)) {
        // The previous index sector is still intact on flash; restore RAM.
        memcpy(entries_, s_entries_scratch, static_cast<size_t>(count_) * sizeof(Entry));
        Unlock();
        return false;
    }
    entries_[count_ - 1] = Entry{};
    memcpy(bitmap_, new_bm, kBitmapBytes);
    count_ -= 1;
    revision_ = revision_ + 1;
    const int remaining = count_;
    const int used = CountUsedSectors(bitmap_);
    char label[sizeof(removed.name)];
    snprintf(label, sizeof(label), "%s", removed.name);
    Unlock();
    ESP_LOGI(TAG, "removed photo %s, %d left, %d/%d sectors used", label, remaining, used,
             kTotalSectors);
    return true;
}

bool PhotoAlbum::Move(int from, int to) {
    Lock();
    if (!store_ok_ || count_ == 0 || from < 0 || from >= count_) {
        Unlock();
        return false;
    }
    if (to < 0) {
        to = 0;
    }
    if (to >= count_) {
        to = count_ - 1;
    }
    if (to == from) {
        Unlock();
        return true;
    }
    memcpy(s_entries_scratch, entries_, static_cast<size_t>(count_) * sizeof(Entry));
    const Entry moved = entries_[from];
    if (from < to) {
        for (int i = from; i < to; ++i) {
            entries_[i] = entries_[i + 1];
        }
    } else {
        for (int i = from; i > to; --i) {
            entries_[i] = entries_[i - 1];
        }
    }
    entries_[to] = moved;
    if (!WriteIndexLocked(entries_, count_, bitmap_)) {
        memcpy(entries_, s_entries_scratch, static_cast<size_t>(count_) * sizeof(Entry));
        Unlock();
        return false;
    }
    revision_ = revision_ + 1;
    Unlock();
    ESP_LOGI(TAG, "moved photo %d -> %d", from, to);
    return true;
}
