#include "photo_album.h"

#include <cstdio>
#include <cstring>

#include <esp_err.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_rom_crc.h>
#include <esp_timer.h>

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

// On-flash index header. Kept at global scope so the forward declaration in
// photo_album.h names the same type.
struct __attribute__((packed)) IndexHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t seq;
    uint32_t data_used;
    uint32_t crc;
};

namespace {

// ---- On-flash layout ------------------------------------------------------
//
// The 8 MB "assets" partition holds the mmap'ed assets pack from offset 0
// (~3.9 MB in this build) followed by erased flash. The album owns the LAST
// 2 MB of that partition:
//
//   0x000000 .. 0x000FFF   index slot A (4 KB sector)
//   0x001000 .. 0x001FFF   index slot B (4 KB sector)
//   0x002000 .. 0x1FFFFF   data area: JPEG blobs, each padded up to a 4 KB
//                          sector boundary, appended at data_used
//
// The two index sectors are written alternately (higher seq wins) so a power
// loss while saving leaves the previous index intact. Each entry keeps its own
// CRC; the header CRC covers header + entry table. Because the region starts at
// 6 MB, an assets download (<= ~4 MB) never erases it; if a future assets pack
// ever reaches into it, the magic/CRC check reports an empty library instead
// of decoding garbage.
constexpr const char* kAssetsLabel = "assets";
constexpr uint32_t kRegionOffset = 6u * 1024u * 1024u;
constexpr size_t kRegionSize = 2u * 1024u * 1024u;
constexpr size_t kSectorSize = 4096;
constexpr size_t kDataAreaOffset = 2 * kSectorSize;
constexpr size_t kDataAreaSize = kRegionSize - kDataAreaOffset;
constexpr uint32_t kIndexMagic = 0x4D424C41;  // "ALBM" little-endian
constexpr uint16_t kIndexVersion = 1;
constexpr size_t kEntrySize = 36;             // sizeof(PhotoAlbum::Entry)
constexpr size_t kIndexBlobMax =
    sizeof(IndexHeader) + static_cast<size_t>(PhotoAlbum::kMaxPhotos) * kEntrySize;

// Shared scratch buffers, only touched while the album mutex is held.
uint8_t s_index_buf[kIndexBlobMax];
PhotoAlbum::Entry s_entry_scratch[PhotoAlbum::kMaxPhotos];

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

inline size_t AlignUp(size_t v, size_t a) {
    return (v + a - 1) & ~(a - 1);
}

inline uint32_t Crc32(uint32_t seed, const void* data, size_t len) {
    return esp_rom_crc32_le(seed, static_cast<const uint8_t*>(data),
                            static_cast<uint32_t>(len));
}

uint32_t IndexCrc(const IndexHeader& header, const PhotoAlbum::Entry* entries, int count) {
    IndexHeader tmp = header;
    tmp.crc = 0;
    uint32_t c = Crc32(0, &tmp, sizeof(tmp));
    if (count > 0 && entries != nullptr) {
        c = Crc32(c, entries, static_cast<size_t>(count) * sizeof(PhotoAlbum::Entry));
    }
    return c;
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

}  // namespace

PhotoAlbum& PhotoAlbum::GetInstance() {
    static PhotoAlbum instance;
    return instance;
}

PhotoAlbum::PhotoAlbum() {
    static_assert(sizeof(Entry) == kEntrySize, "on-flash entry layout changed");
    mutex_ = xSemaphoreCreateMutex();
    Lock();
    if (LocatePartitionLocked()) {
        store_ok_ = LoadIndexLocked();
    } else {
        store_ok_ = false;
    }
    Unlock();
    ESP_LOGI(TAG, "store %s: %d photo(s), %u/%u bytes used", store_ok_ ? "ready" : "unavailable",
             count_, static_cast<unsigned>(data_used_), static_cast<unsigned>(kDataAreaSize));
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

bool PhotoAlbum::ReadSlotLocked(int slot, IndexHeader* hdr, Entry* out_entries, int* count_out,
                                uint32_t* used_out) {
    const size_t off = kRegionOffset + static_cast<size_t>(slot) * kSectorSize;
    if (esp_partition_read(partition_, off, s_index_buf, kIndexBlobMax) != ESP_OK) {
        return false;
    }
    IndexHeader h = {};
    memcpy(&h, s_index_buf, sizeof(h));
    if (h.magic != kIndexMagic || h.version != kIndexVersion) {
        return false;
    }
    if (h.count > kMaxPhotos || h.data_used > kDataAreaSize ||
        (h.data_used % kSectorSize) != 0) {
        return false;
    }
    const Entry* on_flash = reinterpret_cast<const Entry*>(s_index_buf + sizeof(h));
    if (IndexCrc(h, on_flash, h.count) != h.crc) {
        return false;
    }
    int valid = 0;
    for (int i = 0; i < h.count; ++i) {
        Entry e = {};
        memcpy(&e, on_flash + i, sizeof(e));
        if (e.size == 0 || e.size > kMaxJpegBytes || (e.offset % kSectorSize) != 0) {
            return false;
        }
        if (static_cast<uint64_t>(e.offset) + AlignUp(e.size, kSectorSize) > h.data_used) {
            return false;
        }
        out_entries[valid++] = e;
    }
    *hdr = h;
    *count_out = valid;
    *used_out = h.data_used;
    return true;
}

bool PhotoAlbum::LoadIndexLocked() {
    IndexHeader h0 = {};
    IndexHeader h1 = {};
    int c0 = 0;
    int c1 = 0;
    uint32_t u0 = 0;
    uint32_t u1 = 0;
    const bool ok0 = ReadSlotLocked(0, &h0, entries_, &c0, &u0);
    const bool ok1 = ReadSlotLocked(1, &h1, s_entry_scratch, &c1, &u1);
    if (!ok0 && !ok1) {
        count_ = 0;
        seq_ = 0;
        data_used_ = 0;
        active_slot_ = -1;
        return true;
    }
    if (ok1 && (!ok0 || h1.seq > h0.seq)) {
        memcpy(entries_, s_entry_scratch, static_cast<size_t>(c1) * sizeof(Entry));
        count_ = c1;
        seq_ = h1.seq;
        data_used_ = u1;
        active_slot_ = 1;
    } else {
        count_ = c0;
        seq_ = h0.seq;
        data_used_ = u0;
        active_slot_ = 0;
    }
    return true;
}

bool PhotoAlbum::WriteIndexLocked(const Entry* entries, int count, uint32_t data_used) {
    if (!store_ok_ || partition_ == nullptr || count < 0 || count > kMaxPhotos) {
        return false;
    }
    IndexHeader h = {};
    h.magic = kIndexMagic;
    h.version = kIndexVersion;
    h.count = static_cast<uint16_t>(count);
    h.seq = seq_ + 1;
    h.data_used = data_used;
    memcpy(s_index_buf, &h, sizeof(h));
    if (count > 0) {
        memcpy(s_index_buf + sizeof(h), entries, static_cast<size_t>(count) * sizeof(Entry));
    }
    h.crc = IndexCrc(h, reinterpret_cast<const Entry*>(s_index_buf + sizeof(h)), count);
    memcpy(s_index_buf, &h, sizeof(h));

    // Alternate sectors so the previously saved index stays intact until the
    // new one is fully written.
    const int target = (active_slot_ == 0) ? 1 : 0;
    const size_t off = kRegionOffset + static_cast<size_t>(target) * kSectorSize;
    const size_t blob_len = sizeof(h) + static_cast<size_t>(count) * sizeof(Entry);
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

bool PhotoAlbum::CompactLocked() {
    if (count_ == 0) {
        if (!WriteIndexLocked(entries_, 0, 0)) {
            return false;
        }
        data_used_ = 0;
        return true;
    }
    size_t total = 0;
    for (int i = 0; i < count_; ++i) {
        total += AlignUp(entries_[i].size, kSectorSize);
    }
    if (total > kDataAreaSize) {
        return false;
    }

    // Read every live blob into PSRAM first: the data area is erased before it
    // is rewritten, so in-place shuffling would need sector games we don't want.
    uint8_t* tmp = static_cast<uint8_t*>(heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (tmp == nullptr) {
        ESP_LOGE(TAG, "compact: no PSRAM for %u bytes", static_cast<unsigned>(total));
        return false;
    }
    size_t pos = 0;
    bool ok = true;
    for (int i = 0; i < count_ && ok; ++i) {
        const Entry& old = entries_[i];
        if (esp_partition_read(partition_, kRegionOffset + kDataAreaOffset + old.offset,
                               tmp + pos, old.size) != ESP_OK) {
            ok = false;
            break;
        }
        s_entry_scratch[i] = old;
        s_entry_scratch[i].offset = static_cast<uint32_t>(pos);
        pos += AlignUp(old.size, kSectorSize);
    }
    if (ok) {
        ok = esp_partition_erase_range(partition_, kRegionOffset + kDataAreaOffset, total) == ESP_OK;
    }
    for (int i = 0; i < count_ && ok; ++i) {
        const Entry& e = s_entry_scratch[i];
        if (esp_partition_write(partition_, kRegionOffset + kDataAreaOffset + e.offset,
                                tmp + e.offset, e.size) != ESP_OK) {
            ok = false;
        }
    }
    heap_caps_free(tmp);

    if (ok) {
        ok = WriteIndexLocked(s_entry_scratch, count_, static_cast<uint32_t>(total));
    }
    if (!ok) {
        // The data area no longer matches the old index. Drop to an empty index
        // so the album falls back to the demo photos instead of decoding
        // damaged blobs; the next upload starts from a clean slate.
        ESP_LOGE(TAG, "compact failed; resetting library index");
        if (WriteIndexLocked(entries_, 0, 0)) {
            count_ = 0;
            data_used_ = 0;
            revision_ = revision_ + 1;
        }
        return false;
    }
    memcpy(entries_, s_entry_scratch, static_cast<size_t>(count_) * sizeof(Entry));
    data_used_ = static_cast<uint32_t>(total);
    ESP_LOGI(TAG, "compacted %d photo(s) into %u bytes", count_, static_cast<unsigned>(total));
    return true;
}

void PhotoAlbum::Refresh() {
    Lock();
    if (store_ok_) {
        if (!LoadIndexLocked()) {
            count_ = 0;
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
    const size_t slot = AlignUp(len, kSectorSize);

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
    if (data_used_ + slot > kDataAreaSize && !CompactLocked()) {
        Unlock();
        return -1;
    }
    if (data_used_ + slot > kDataAreaSize) {
        ESP_LOGW(TAG, "no room for a %u-byte photo", static_cast<unsigned>(len));
        Unlock();
        return -1;
    }

    const size_t flash_off = kRegionOffset + kDataAreaOffset + data_used_;
    esp_err_t err = esp_partition_erase_range(partition_, flash_off, slot);
    if (err == ESP_OK) {
        err = esp_partition_write(partition_, flash_off, jpeg, len);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "photo write failed: %s", esp_err_to_name(err));
        Unlock();
        return -1;
    }

    Entry e = {};
    e.offset = data_used_;
    e.size = static_cast<uint32_t>(len);
    e.crc = Crc32(0, jpeg, len);
    SanitizeName(name, e.name, sizeof(e.name));
    char label[sizeof(e.name)];
    snprintf(label, sizeof(label), "%s", e.name);

    entries_[count_] = e;
    const uint32_t new_used = static_cast<uint32_t>(data_used_ + slot);
    if (!WriteIndexLocked(entries_, count_ + 1, new_used)) {
        entries_[count_] = Entry{};
        Unlock();
        return -1;
    }
    count_ += 1;
    data_used_ = new_used;
    revision_ = revision_ + 1;
    const int pos = count_ - 1;
    Unlock();

    ESP_LOGI(TAG, "added photo %d/%d: %s (%u bytes)", pos + 1, kMaxPhotos, label,
             static_cast<unsigned>(len));
    return pos;
}

bool PhotoAlbum::Remove(int index) {
    Lock();
    if (!store_ok_ || count_ == 0 || index < 0 || index >= count_) {
        Unlock();
        return false;
    }
    const Entry removed = entries_[index];
    for (int i = index; i + 1 < count_; ++i) {
        entries_[i] = entries_[i + 1];
    }
    if (!WriteIndexLocked(entries_, count_ - 1, data_used_)) {
        // The previous index sector is still intact on flash; restore RAM.
        for (int i = count_ - 1; i > index; --i) {
            entries_[i] = entries_[i - 1];
        }
        entries_[index] = removed;
        Unlock();
        return false;
    }
    entries_[count_ - 1] = Entry{};
    count_ -= 1;
    revision_ = revision_ + 1;
    const int remaining = count_;
    char label[sizeof(removed.name)];
    snprintf(label, sizeof(label), "%s", removed.name);
    Unlock();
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
    memcpy(s_entry_scratch, entries_, static_cast<size_t>(count_) * sizeof(Entry));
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
    if (!WriteIndexLocked(entries_, count_, data_used_)) {
        memcpy(entries_, s_entry_scratch, static_cast<size_t>(count_) * sizeof(Entry));
        Unlock();
        return false;
    }
    revision_ = revision_ + 1;
    Unlock();
    ESP_LOGI(TAG, "moved photo %d -> %d", from, to);
    return true;
}
