#include "photo_album.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>

#include "jpeg_to_image.h"
#include "sd_storage.h"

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

// ---- On-card layout -------------------------------------------------------
//
//   /sdcard/album/index_a.bin   alternating index snapshots (slot 0 / 1)
//   /sdcard/album/index_b.bin
//   /sdcard/album/p<id>.jpg     one file per photo (id = Entry::offset)
//
// Index v3: magic, version 3, count, seq, crc, next_id, then `count` Entry
// records (37 bytes each). The two index files alternate and the higher seq
// wins, so a power loss while saving leaves the previous index intact.
// A photo file is written and closed before the index that references it, and
// removed only after the index that dropped it, so the index never points at
// a missing blob on a clean path.
constexpr const char* kAlbumDir = "/sdcard/album";
constexpr const char* kIndexName[2] = {"index_a.bin", "index_b.bin"};
constexpr uint32_t kIndexMagic = 0x4D424C41;  // "ALBM" little-endian
constexpr uint16_t kIndexVersionV3 = 3;
constexpr size_t kEntrySize = sizeof(PhotoAlbum::Entry);  // 37

struct __attribute__((packed)) IndexHeaderV3 {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t seq;
    uint32_t crc;
    uint32_t next_id;
};
static_assert(sizeof(IndexHeaderV3) == 20, "v3 header layout changed");
static_assert(kEntrySize == 37, "entry layout changed");

constexpr size_t kIndexBlobMax =
    sizeof(IndexHeaderV3) + static_cast<size_t>(PhotoAlbum::kMaxPhotos) * kEntrySize;

// ---- Legacy flash layout (v1/v2, read-only migration source) --------------
//
// Older firmware kept up to 64 photos in the LAST 2 MB of the 8 MB "assets"
// partition: two 4 KB index sectors followed by a 510-sector data area.
constexpr const char* kAssetsLabel = "assets";
constexpr size_t kLegacyRegionOffset = 6u * 1024u * 1024u;
constexpr size_t kLegacyRegionSize = 2u * 1024u * 1024u;
constexpr size_t kLegacySectorSize = 4096;
constexpr size_t kLegacyDataAreaOffset = 2 * kLegacySectorSize;
constexpr size_t kLegacyDataAreaSize = kLegacyRegionSize - kLegacyDataAreaOffset;
constexpr int kLegacyTotalSectors = static_cast<int>(kLegacyDataAreaSize / kLegacySectorSize);
constexpr int kLegacyBitmapBytes = (kLegacyTotalSectors + 7) / 8;  // 64
constexpr int kLegacyMaxPhotos = 64;
constexpr uint16_t kLegacyVersionV2 = 2;
constexpr uint16_t kLegacyVersionV1 = 1;
constexpr size_t kLegacyEntrySizeV1 = 36;

struct __attribute__((packed)) LegacyHeaderV2 {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t seq;
    uint32_t crc;
    uint8_t bitmap[kLegacyBitmapBytes];
};

struct __attribute__((packed)) LegacyHeaderV1 {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t seq;
    uint32_t data_used;
    uint32_t crc;
};

struct __attribute__((packed)) LegacyEntryV1 {
    uint32_t offset;
    uint32_t size;
    uint32_t crc;
    char name[24];
};

static_assert(sizeof(LegacyHeaderV2) == 80, "legacy v2 header layout changed");
static_assert(sizeof(LegacyHeaderV1) == 20, "legacy v1 header layout changed");
static_assert(sizeof(LegacyEntryV1) == kLegacyEntrySizeV1, "legacy entry layout changed");
static_assert(PhotoAlbum::kMaxPhotos <= 64 || sizeof(LegacyHeaderV2) + 64 * 37 <= kIndexBlobMax,
              "legacy index must fit the scratch blob");

constexpr size_t kLegacyBlobMax = 4096;  // > 80 + 64 * 37 (2448)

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

inline uint32_t Crc32(uint32_t seed, const void* data, size_t len) {
    return esp_rom_crc32_le(seed, static_cast<const uint8_t*>(data), static_cast<uint32_t>(len));
}

uint32_t IndexCrcV3(const IndexHeaderV3& header, const PhotoAlbum::Entry* entries, int count) {
    IndexHeaderV3 tmp = header;
    tmp.crc = 0;
    uint32_t c = Crc32(0, &tmp, sizeof(tmp));
    if (count > 0 && entries != nullptr) {
        c = Crc32(c, entries, static_cast<size_t>(count) * kEntrySize);
    }
    return c;
}

bool ValidEntryV3(const PhotoAlbum::Entry& e) {
    if (e.size == 0 || e.size > PhotoAlbum::kMaxJpegBytes || e.offset == 0) {
        return false;
    }
    for (size_t i = 0; i < sizeof(e.name); ++i) {
        if (e.name[i] == '\0') {
            return true;
        }
    }
    return false;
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

bool RangeAllSet(const uint8_t* bm, int start, int sectors) {
    if (start < 0 || sectors <= 0 || start + sectors > kLegacyTotalSectors) {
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
    for (int s = 0; s < kLegacyTotalSectors; ++s) {
        if (BitTest(bm, s)) {
            ++used;
        }
    }
    return used;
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

// ---- Legacy flash readers (migration only) --------------------------------

inline int LegacySectorCount(size_t bytes) {
    return static_cast<int>((bytes + kLegacySectorSize - 1) / kLegacySectorSize);
}

bool LegacyEntrySpan(const PhotoAlbum::Entry& e, int* start_out, int* sectors_out) {
    if (e.size == 0 || e.size > PhotoAlbum::kMaxJpegBytes || (e.offset % kLegacySectorSize) != 0) {
        return false;
    }
    const int start = static_cast<int>(e.offset / kLegacySectorSize);
    const int n = LegacySectorCount(e.size);
    if (start < 0 || n <= 0 || start + n > kLegacyTotalSectors) {
        return false;
    }
    *start_out = start;
    *sectors_out = n;
    return true;
}

uint32_t LegacyIndexCrcV2(const LegacyHeaderV2& header, const PhotoAlbum::Entry* entries, int count) {
    LegacyHeaderV2 tmp = header;
    tmp.crc = 0;
    uint32_t c = Crc32(0, &tmp, sizeof(tmp));
    if (count > 0 && entries != nullptr) {
        c = Crc32(c, entries, static_cast<size_t>(count) * kEntrySize);
    }
    return c;
}

uint32_t LegacyIndexCrcV1(const LegacyHeaderV1& header, const LegacyEntryV1* entries, int count) {
    LegacyHeaderV1 tmp = header;
    tmp.crc = 0;
    uint32_t c = Crc32(0, &tmp, sizeof(tmp));
    if (count > 0 && entries != nullptr) {
        c = Crc32(c, entries, static_cast<size_t>(count) * kLegacyEntrySizeV1);
    }
    return c;
}

bool ReadLegacySlot(const esp_partition_t* part, int slot, uint8_t* blob, int* count_out,
                    uint32_t* seq_out, PhotoAlbum::Entry* entries_out, uint8_t* bitmap_out) {
    const size_t off = kLegacyRegionOffset + static_cast<size_t>(slot) * kLegacySectorSize;
    if (esp_partition_read(part, off, blob, kLegacyBlobMax) != ESP_OK) {
        return false;
    }
    uint32_t magic = 0;
    uint16_t version = 0;
    memcpy(&magic, blob, sizeof(magic));
    memcpy(&version, blob + offsetof(LegacyHeaderV2, version), sizeof(version));
    if (magic != kIndexMagic) {
        return false;
    }

    if (version == kLegacyVersionV2) {
        LegacyHeaderV2 h = {};
        memcpy(&h, blob, sizeof(h));
        if (h.count > kLegacyMaxPhotos) {
            return false;
        }
        // Bits beyond the data area (sectors 510, 511) must be clear.
        if ((h.bitmap[kLegacyBitmapBytes - 1] & 0xC0) != 0) {
            return false;
        }
        const int count = static_cast<int>(h.count);
        memcpy(entries_out, blob + sizeof(LegacyHeaderV2),
               static_cast<size_t>(count) * kEntrySize);
        if (LegacyIndexCrcV2(h, entries_out, count) != h.crc) {
            return false;
        }
        int sum = 0;
        for (int i = 0; i < count; ++i) {
            int start = 0;
            int n = 0;
            if (!LegacyEntrySpan(entries_out[i], &start, &n) ||
                !RangeAllSet(h.bitmap, start, n)) {
                return false;
            }
            sum += n;
        }
        if (sum != CountUsedSectors(h.bitmap)) {
            return false;
        }
        memcpy(bitmap_out, h.bitmap, kLegacyBitmapBytes);
        *count_out = count;
        *seq_out = h.seq;
        return true;
    }

    if (version == kLegacyVersionV1) {
        LegacyHeaderV1 h = {};
        memcpy(&h, blob, sizeof(h));
        if (h.count > kLegacyMaxPhotos || h.data_used > kLegacyDataAreaSize ||
            (h.data_used % kLegacySectorSize) != 0) {
            return false;
        }
        const int count = static_cast<int>(h.count);
        const LegacyEntryV1* on_flash = nullptr;
        if (count > 0) {
            on_flash = reinterpret_cast<const LegacyEntryV1*>(blob + sizeof(LegacyHeaderV1));
            if (LegacyIndexCrcV1(h, on_flash, count) != h.crc) {
                return false;
            }
        }
        memset(bitmap_out, 0, kLegacyBitmapBytes);
        const int used_limit = static_cast<int>(h.data_used / kLegacySectorSize);
        for (int i = 0; i < count; ++i) {
            LegacyEntryV1 ev = {};
            memcpy(&ev, blob + sizeof(LegacyHeaderV1) +
                            static_cast<size_t>(i) * kLegacyEntrySizeV1,
                   sizeof(ev));
            PhotoAlbum::Entry e = {};
            e.offset = ev.offset;
            e.size = ev.size;
            e.crc = ev.crc;
            memcpy(e.name, ev.name, sizeof(e.name));
            e.flags = 0;
            int start = 0;
            int n = 0;
            if (!LegacyEntrySpan(e, &start, &n) || start + n > used_limit) {
                return false;
            }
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

}  // namespace

PhotoAlbum& PhotoAlbum::GetInstance() {
    static PhotoAlbum instance;
    return instance;
}

PhotoAlbum::PhotoAlbum() {
    mutex_ = xSemaphoreCreateMutex();
    Lock();
    store_ok_ = InitStoreLocked();
    Unlock();
    ESP_LOGI(TAG, "store %s: %d photo(s), next_id=%lu", store_ok_ ? "ready" : "unavailable",
             count_, static_cast<unsigned long>(next_id_));
}

PhotoAlbum::~PhotoAlbum() {
    if (entries_ != nullptr) {
        heap_caps_free(entries_);
        entries_ = nullptr;
    }
    if (scratch_entries_ != nullptr) {
        heap_caps_free(scratch_entries_);
        scratch_entries_ = nullptr;
    }
    if (blob_buf_ != nullptr) {
        heap_caps_free(blob_buf_);
        blob_buf_ = nullptr;
    }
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

void PhotoAlbum::PhotoPath(uint32_t id, char* out, size_t cap) {
    snprintf(out, cap, "%s/p%08lx.jpg", kAlbumDir, static_cast<unsigned long>(id));
}

bool PhotoAlbum::AllocBuffersLocked() {
    if (entries_ != nullptr && scratch_entries_ != nullptr && blob_buf_ != nullptr) {
        return true;
    }
    const size_t table = static_cast<size_t>(kMaxPhotos) * sizeof(Entry);
    if (entries_ == nullptr) {
        entries_ = static_cast<Entry*>(
            heap_caps_malloc(table, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (scratch_entries_ == nullptr) {
        scratch_entries_ = static_cast<Entry*>(
            heap_caps_malloc(table, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (blob_buf_ == nullptr) {
        blob_buf_ = static_cast<uint8_t*>(
            heap_caps_malloc(kIndexBlobMax, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (entries_ == nullptr || scratch_entries_ == nullptr || blob_buf_ == nullptr) {
        ESP_LOGE(TAG, "no PSRAM for album buffers (%u bytes)", static_cast<unsigned>(table * 2));
        if (entries_ != nullptr) {
            heap_caps_free(entries_);
            entries_ = nullptr;
        }
        if (scratch_entries_ != nullptr) {
            heap_caps_free(scratch_entries_);
            scratch_entries_ = nullptr;
        }
        if (blob_buf_ != nullptr) {
            heap_caps_free(blob_buf_);
            blob_buf_ = nullptr;
        }
        return false;
    }
    memset(entries_, 0, table);
    memset(scratch_entries_, 0, table);
    return true;
}

bool PhotoAlbum::InitStoreLocked() {
    if (!AllocBuffersLocked()) {
        return false;
    }
    SdStorage& sd = SdStorage::GetInstance();
    if (!sd.EnsureMounted()) {
        return false;
    }
    if (!sd.EnsureDir(kAlbumDir)) {
        ESP_LOGW(TAG, "cannot create %s", kAlbumDir);
        return false;
    }
    if (!LoadIndexLocked()) {
        return false;
    }
    if (active_slot_ < 0) {
        // The card has no index yet: copy the legacy flash album over once.
        MigrateLegacyFlashLocked();
    }
    return true;
}

bool PhotoAlbum::LoadIndexLocked() {
    if (entries_ == nullptr || scratch_entries_ == nullptr || blob_buf_ == nullptr) {
        return false;
    }
    int c0 = 0;
    int c1 = 0;
    uint32_t s0 = 0;
    uint32_t s1 = 0;
    uint32_t n0 = 1;
    uint32_t n1 = 1;
    // Slot 0 parses straight into the live table; slot 1 into scratch.
    const bool ok0 = ReadIndexSlotLocked(0, &c0, &s0, &n0, entries_);
    const bool ok1 = ReadIndexSlotLocked(1, &c1, &s1, &n1, scratch_entries_);
    if (!ok0 && !ok1) {
        count_ = 0;
        seq_ = 0;
        active_slot_ = -1;
        next_id_ = 1;
        return true;
    }
    uint32_t next_id = 1;
    if (ok1 && (!ok0 || s1 > s0)) {
        memcpy(entries_, scratch_entries_, static_cast<size_t>(c1) * sizeof(Entry));
        count_ = c1;
        seq_ = s1;
        active_slot_ = 1;
        next_id = n1;
    } else {
        count_ = c0;
        seq_ = s0;
        active_slot_ = 0;
        next_id = n0;
    }
    // The next file id must always be above every id still in the index.
    uint32_t max_id = 0;
    for (int i = 0; i < count_; ++i) {
        if (entries_[i].offset > max_id) {
            max_id = entries_[i].offset;
        }
    }
    next_id_ = (next_id > max_id) ? next_id : max_id + 1;
    if (next_id_ == 0) {
        next_id_ = 1;
    }
    return true;
}

bool PhotoAlbum::ReadIndexSlotLocked(int slot, int* count_out, uint32_t* seq_out,
                                     uint32_t* next_id_out, Entry* entries_out) {
    if (blob_buf_ == nullptr || entries_out == nullptr || slot < 0 || slot > 1) {
        return false;
    }
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", kAlbumDir, kIndexName[slot]);
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long fsz = ftell(f);
    if (fsz < static_cast<long>(sizeof(IndexHeaderV3)) ||
        fsz > static_cast<long>(kIndexBlobMax) || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    const size_t len = static_cast<size_t>(fsz);
    const bool read_ok = fread(blob_buf_, 1, len, f) == len;
    fclose(f);
    if (!read_ok) {
        return false;
    }
    IndexHeaderV3 h = {};
    memcpy(&h, blob_buf_, sizeof(h));
    if (h.magic != kIndexMagic || h.version != kIndexVersionV3) {
        return false;
    }
    if (h.count > kMaxPhotos || h.next_id == 0) {
        return false;
    }
    if (len != sizeof(h) + static_cast<size_t>(h.count) * kEntrySize) {
        return false;
    }
    if (h.count > 0) {
        memcpy(entries_out, blob_buf_ + sizeof(h), static_cast<size_t>(h.count) * kEntrySize);
    }
    if (IndexCrcV3(h, entries_out, h.count) != h.crc) {
        return false;
    }
    for (int i = 0; i < static_cast<int>(h.count); ++i) {
        if (!ValidEntryV3(entries_out[i])) {
            return false;
        }
    }
    *count_out = static_cast<int>(h.count);
    *seq_out = h.seq;
    *next_id_out = h.next_id;
    return true;
}

bool PhotoAlbum::WriteIndexLocked(const Entry* entries, int count, uint32_t next_id) {
    // Note: store_ok_ is not checked here because the first index write can
    // happen inside InitStoreLocked() (legacy flash migration) before the
    // caller stores its return value.
    if (blob_buf_ == nullptr || count < 0 || count > kMaxPhotos || next_id == 0 ||
        (count > 0 && entries == nullptr)) {
        return false;
    }
    IndexHeaderV3 h = {};
    h.magic = kIndexMagic;
    h.version = kIndexVersionV3;
    h.count = static_cast<uint16_t>(count);
    h.seq = seq_ + 1;
    h.next_id = next_id;
    h.crc = IndexCrcV3(h, entries, count);
    memcpy(blob_buf_, &h, sizeof(h));
    if (count > 0) {
        memcpy(blob_buf_ + sizeof(h), entries, static_cast<size_t>(count) * kEntrySize);
    }
    const size_t blob_len = sizeof(h) + static_cast<size_t>(count) * kEntrySize;

    // Alternate files so the previously saved index stays intact until the
    // new one is fully written.
    const int target = (active_slot_ == 0) ? 1 : 0;
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", kAlbumDir, kIndexName[target]);
    FILE* f = fopen(path, "wb");
    bool ok = (f != nullptr);
    if (ok) {
        ok = fwrite(blob_buf_, 1, blob_len, f) == blob_len;
    }
    if (ok) {
        ok = fflush(f) == 0;
    }
    if (f != nullptr && fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        ESP_LOGE(TAG, "index write failed: %s", path);
        return false;
    }
    seq_ = h.seq;
    active_slot_ = target;
    return true;
}

bool PhotoAlbum::MigrateLegacyFlashLocked() {
    if (blob_buf_ == nullptr) {
        return false;
    }
    const esp_partition_t* part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, kAssetsLabel);
    if (part == nullptr || part->size < kLegacyRegionOffset + kLegacyRegionSize) {
        return false;
    }
    int c0 = 0;
    int c1 = 0;
    uint32_t s0 = 0;
    uint32_t s1 = 0;
    uint8_t bm[kLegacyBitmapBytes];
    uint8_t bm_scratch[kLegacyBitmapBytes];
    const bool ok0 = ReadLegacySlot(part, 0, blob_buf_, &c0, &s0, entries_, bm);
    const bool ok1 = ReadLegacySlot(part, 1, blob_buf_, &c1, &s1, scratch_entries_, bm_scratch);
    int legacy_count = 0;
    if (ok1 && (!ok0 || s1 > s0)) {
        memcpy(entries_, scratch_entries_, static_cast<size_t>(c1) * sizeof(Entry));
        legacy_count = c1;
    } else if (ok0) {
        legacy_count = c0;
    }
    if (legacy_count <= 0) {
        count_ = 0;
        next_id_ = 1;
        return false;
    }

    uint8_t* jpeg =
        static_cast<uint8_t*>(heap_caps_malloc(kMaxJpegBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (jpeg == nullptr) {
        count_ = 0;
        next_id_ = 1;
        return false;
    }
    uint32_t nid = 1;
    int migrated = 0;
    bool ok = true;
    for (int i = 0; i < legacy_count && ok; ++i) {
        const Entry old = entries_[i];
        if (old.size == 0 || old.size > kMaxJpegBytes) {
            ok = false;
            break;
        }
        const size_t off = kLegacyRegionOffset + kLegacyDataAreaOffset + old.offset;
        if (esp_partition_read(part, off, jpeg, old.size) != ESP_OK ||
            Crc32(0, jpeg, old.size) != old.crc) {
            ok = false;
            break;
        }
        char path[64];
        PhotoPath(nid, path, sizeof(path));
        FILE* f = fopen(path, "wb");
        bool w = (f != nullptr);
        if (w) {
            w = fwrite(jpeg, 1, old.size, f) == old.size;
        }
        if (w) {
            w = fflush(f) == 0;
        }
        if (f != nullptr && fclose(f) != 0) {
            w = false;
        }
        if (!w) {
            remove(path);
            ok = false;
            break;
        }
        entries_[i] = old;
        entries_[i].offset = nid;
        entries_[i].flags = 0;
        ++nid;
        ++migrated;
    }
    heap_caps_free(jpeg);

    auto cleanup_partial = [&nid]() {
        for (uint32_t id = 1; id < nid; ++id) {
            char path[64];
            PhotoPath(id, path, sizeof(path));
            remove(path);
        }
    };

    if (!ok || migrated != legacy_count) {
        cleanup_partial();
        count_ = 0;
        next_id_ = 1;
        ESP_LOGW(TAG, "legacy flash album migration failed; starting empty");
        return false;
    }
    active_slot_ = -1;
    seq_ = 0;
    if (!WriteIndexLocked(entries_, legacy_count, nid)) {
        cleanup_partial();
        count_ = 0;
        next_id_ = 1;
        return false;
    }
    count_ = legacy_count;
    next_id_ = nid;
    revision_ = revision_ + 1;
    ESP_LOGI(TAG, "migrated %d legacy flash photo(s) to %s", migrated, kAlbumDir);
    return true;
}

void PhotoAlbum::Refresh() {
    Lock();
    if (!store_ok_) {
        store_ok_ = InitStoreLocked();
    } else if (!LoadIndexLocked()) {
        count_ = 0;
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
    char path[64];
    PhotoPath(e.offset, path, sizeof(path));
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        ESP_LOGW(TAG, "photo open failed: %s", e.name);
        return false;
    }
    const bool rd = fread(dst, 1, e.size, f) == e.size;
    fclose(f);
    if (!rd) {
        ESP_LOGW(TAG, "photo read failed: %s", e.name);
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
        file_buf =
            static_cast<uint8_t*>(heap_caps_malloc(e.size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (file_buf == nullptr) {
            ESP_LOGW(TAG, "no PSRAM for %u-byte photo", static_cast<unsigned>(e.size));
        } else {
            char path[64];
            PhotoPath(e.offset, path, sizeof(path));
            FILE* f = fopen(path, "rb");
            bool rd = (f != nullptr) && fread(file_buf, 1, e.size, f) == e.size;
            if (f != nullptr) {
                fclose(f);
            }
            if (rd && Crc32(0, file_buf, e.size) == e.crc) {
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

    ESP_LOGI(TAG, "show %d/%d %s (%ux%u)", index + 1, total, label, static_cast<unsigned>(w),
             static_cast<unsigned>(h));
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

    Lock();
    if (!store_ok_) {
        // Card inserted after boot: try once to bring the store up now.
        store_ok_ = InitStoreLocked();
        if (!store_ok_) {
            Unlock();
            return -1;
        }
    }
    if (count_ >= kMaxPhotos) {
        ESP_LOGW(TAG, "library full (%d photos)", kMaxPhotos);
        Unlock();
        return -1;
    }

    const uint32_t id = next_id_;
    char path[64];
    PhotoPath(id, path, sizeof(path));
    FILE* f = fopen(path, "wb");
    bool w = (f != nullptr);
    if (w) {
        w = fwrite(jpeg, 1, len, f) == len;
    }
    if (w) {
        w = fflush(f) == 0;
    }
    if (f != nullptr && fclose(f) != 0) {
        w = false;
    }
    if (!w) {
        ESP_LOGE(TAG, "photo write failed: %s", path);
        if (f != nullptr) {
            remove(path);
        }
        Unlock();
        return -1;
    }

    Entry e = {};
    e.offset = id;
    e.size = static_cast<uint32_t>(len);
    e.crc = Crc32(0, jpeg, len);
    e.flags = 0;
    SanitizeName(name, e.name, sizeof(e.name));
    char label[sizeof(e.name)];
    snprintf(label, sizeof(label), "%s", e.name);

    entries_[count_] = e;
    if (!WriteIndexLocked(entries_, count_ + 1, id + 1)) {
        entries_[count_] = Entry{};
        remove(path);
        Unlock();
        return -1;
    }
    next_id_ = id + 1;
    count_ += 1;
    revision_ = revision_ + 1;
    const int pos = count_ - 1;
    Unlock();

    SdStorage::GetInstance().RefreshSpace();
    ESP_LOGI(TAG, "added photo %d/%d: %s (%u bytes, id=%lu)", pos + 1, kMaxPhotos, label,
             static_cast<unsigned>(len), static_cast<unsigned long>(id));
    return pos;
}

bool PhotoAlbum::Remove(int index) {
    Lock();
    if (!store_ok_ || count_ == 0 || index < 0 || index >= count_) {
        Unlock();
        return false;
    }
    const Entry removed = entries_[index];
    char label[sizeof(removed.name)];
    snprintf(label, sizeof(label), "%s", removed.name);
    memcpy(scratch_entries_, entries_, static_cast<size_t>(count_) * sizeof(Entry));
    for (int i = index; i + 1 < count_; ++i) {
        entries_[i] = entries_[i + 1];
    }
    if (!WriteIndexLocked(entries_, count_ - 1, next_id_)) {
        // The previous index file is still intact; restore RAM.
        memcpy(entries_, scratch_entries_, static_cast<size_t>(count_) * sizeof(Entry));
        Unlock();
        return false;
    }
    entries_[count_ - 1] = Entry{};
    count_ -= 1;
    revision_ = revision_ + 1;
    const int remaining = count_;
    Unlock();

    // Delete the blob only after the index stopped referencing it.
    char path[64];
    PhotoPath(removed.offset, path, sizeof(path));
    if (remove(path) != 0) {
        ESP_LOGW(TAG, "could not delete %s", path);
    }
    SdStorage::GetInstance().RefreshSpace();
    ESP_LOGI(TAG, "removed photo %s, %d left", label, remaining);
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
    memcpy(scratch_entries_, entries_, static_cast<size_t>(count_) * sizeof(Entry));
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
    if (!WriteIndexLocked(entries_, count_, next_id_)) {
        memcpy(entries_, scratch_entries_, static_cast<size_t>(count_) * sizeof(Entry));
        Unlock();
        return false;
    }
    revision_ = revision_ + 1;
    Unlock();
    ESP_LOGI(TAG, "moved photo %d -> %d", from, to);
    return true;
}
