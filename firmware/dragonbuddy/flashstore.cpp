#include "flashstore.h"
#include <Arduino.h>
#include "esp_partition.h"

namespace {
const esp_partition_t *part = nullptr;
constexpr uint32_t SECTOR = 4096;

bool ensureErased(FlashRegion &r, uint32_t upTo) {            // upTo: bytes from base that must be erased
  if (upTo <= r.erased) return true;
  uint32_t target = (upTo + SECTOR - 1) / SECTOR * SECTOR;
  uint32_t capEnd = (r.cap + SECTOR - 1) / SECTOR * SECTOR;     // erase_range needs whole sectors: a cap like 60000 B ends mid-sector
  if (target > capEnd) target = capEnd;
  if (esp_partition_erase_range(part, r.base + r.erased, target - r.erased) != ESP_OK) return false;
  r.erased = target;
  return true;
}

bool program(FlashRegion &r, const uint8_t *p, size_t n) {
  if (!n) return true;
  if (!ensureErased(r, r.flushed + (uint32_t)n)) return false;
  if (esp_partition_write(part, r.base + r.flushed, p, n) != ESP_OK) return false;
  r.flushed += (uint32_t)n;
  return true;
}
}  // namespace

bool flashStoreInit() {
  if (part) return true;
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (part) Serial.printf("[FLASH] scratch partition at 0x%x, %u KB\n", (unsigned)part->address, (unsigned)(part->size / 1024));
  else Serial.println("[FLASH] no spiffs data partition: no recording / speech storage");
  return part != nullptr;
}

bool flashEraseRange(uint32_t off, uint32_t len) {
  return part && off + len <= part->size && esp_partition_erase_range(part, off, len) == ESP_OK;
}

void flashRegionMarkErased(FlashRegion &r, uint32_t bytes) {
  if (bytes > r.erased && !r.size) r.erased = bytes;
}

void flashRegionInit(FlashRegion &r, uint32_t base, uint32_t cap) {
  r = FlashRegion();
  r.base = base;
  r.cap = cap;
  if (part && (uint64_t)base + cap > part->size) r.cap = base < part->size ? part->size - base : 0;
}

void flashRegionReset(FlashRegion &r) {
  flashRegionUnmap(r);
  r.size = r.erased = r.flushed = 0;
  r.pn = 0;
}

bool flashRegionWrite(FlashRegion &r, const uint8_t *p, size_t n) {
  if (!part || r.mapped) return false;
  bool full = false;
  if (n > r.cap - r.size) { n = r.cap - r.size; full = true; }
  while (n) {
    size_t k = sizeof(r.page) - r.pn;
    if (k > n) k = n;
    memcpy(r.page + r.pn, p, k);
    r.pn += (uint16_t)k;
    p += k;
    n -= k;
    r.size += (uint32_t)k;
    if (r.pn == sizeof(r.page)) {
      if (!program(r, r.page, r.pn)) return false;
      r.pn = 0;
    }
  }
  return !full;
}

bool flashRegionFinish(FlashRegion &r) {
  if (!r.pn) return true;
  bool ok = program(r, r.page, r.pn);
  r.pn = 0;
  return ok;
}

const uint8_t *flashRegionMap(FlashRegion &r) {
  if (!part || !r.size) return nullptr;
  if (r.mapped) return (const uint8_t *)r.mapPtr;
  if (!flashRegionFinish(r)) return nullptr;
  const void *ptr = nullptr;
  esp_partition_mmap_handle_t h;
  if (esp_partition_mmap(part, r.base, r.size, ESP_PARTITION_MMAP_DATA, &ptr, &h) != ESP_OK) return nullptr;
  r.mapPtr = ptr;
  r.mapHandle = (uint32_t)h;
  r.mapped = true;
  return (const uint8_t *)ptr;
}

void flashRegionUnmap(FlashRegion &r) {
  if (!r.mapped) return;
  esp_partition_munmap((esp_partition_mmap_handle_t)r.mapHandle);
  r.mapped = false;
  r.mapPtr = nullptr;
}
