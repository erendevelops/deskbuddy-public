// Scratch storage in the (unused) "spiffs" data partition, accessed with the raw esp_partition API (no file system).
// Used for the recording (mic upload) and the speech clip, so neither needs a big RAM buffer next to the TLS session:
// heap is only ~70 KB free, TLS peaks at ~48 KB. Written sequentially, read back through a flash memory map.
#pragma once
#include <stddef.h>
#include <stdint.h>

struct FlashRegion {
  uint32_t base = 0;          // byte offset inside the partition (4 KB aligned)
  uint32_t cap = 0;           // region size in bytes
  uint32_t size = 0;          // bytes accepted so far
  uint32_t erased = 0;        // bytes (from base) already erased
  uint32_t flushed = 0;       // bytes already programmed
  uint8_t page[256];
  uint16_t pn = 0;
  const void *mapPtr = nullptr;
  uint32_t mapHandle = 0;
  bool mapped = false;
};

// Layout inside the partition (default scheme: 1.4 MB, nothing else uses it).
constexpr uint32_t FLASH_REC_BASE = 0x00000, FLASH_REC_CAP = 0x10000;        // recording (IMA ADPCM)
constexpr uint32_t FLASH_SPEECH_BASE = 0x10000, FLASH_SPEECH_CAP = 0x10000;  // speech clip (IMA ADPCM)

bool flashStoreInit();                                     // finds the partition; false = not available
void flashRegionInit(FlashRegion &r, uint32_t base, uint32_t cap);
void flashRegionReset(FlashRegion &r);                     // forget the content (unmaps)
bool flashRegionWrite(FlashRegion &r, const uint8_t *p, size_t n);   // sequential; false when full (the part that fits IS stored)
bool flashRegionFinish(FlashRegion &r);                    // program the last partial page
bool flashEraseRange(uint32_t partOffset, uint32_t len);          // raw sector erase (partOffset / len multiples of 4 KB)
void flashRegionMarkErased(FlashRegion &r, uint32_t bytes);  // the first `bytes` of the region are already erased (pre-erase): writes skip the erase
const uint8_t *flashRegionMap(FlashRegion &r);             // memory-mapped read pointer to the first r.size bytes, null on failure
void flashRegionUnmap(FlashRegion &r);
