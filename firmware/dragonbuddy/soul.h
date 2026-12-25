// The dragon's identity text (system instruction of the brain call). Default is compiled in (soul_default.h, generated from
// SOUL.md); POST /soul stores an override in NVS (namespace "soul"), which is used from the next question on.
#pragma once
#include <stddef.h>

constexpr size_t SOUL_MAX = 3500;

// Returns the active soul text (never null). When it came from NVS, *heapCopy is a malloc'd buffer the caller must free(),
// otherwise *heapCopy is null and the pointer is a flash constant.
const char *soulLoad(char **heapCopy);
bool soulSave(const char *text, size_t n);   // n > 0 saves, n == 0 removes the override (back to the compiled default)
bool soulIsCustom();
