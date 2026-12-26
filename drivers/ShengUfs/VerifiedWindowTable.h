// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once

#include "verified_root.h"

// Reproduce the owner's ordered block hash table from a read-only window.
// The caller still has to authenticate the complete envelope with vr_open.
template <class ReadBlocks>
static bool hashRootWindow (uint64_t imageBytes, uint8_t *hashes, uint64_t hashBytes, uint8_t *scratch,
                            uint32_t scratchBlocks, ReadBlocks read, const vr_crypto &crypto)
{
  constexpr uint64_t digestBytes = 32;
  const uint64_t blocks = imageBytes / VR_BLOCK_BYTES + (imageBytes % VR_BLOCK_BYTES != 0);
  if (!blocks || hashBytes != blocks * digestBytes || !scratchBlocks) return false;

  for (uint64_t first = 0; first < blocks;) {
    const uint64_t remaining = blocks - first;
    const uint32_t count = remaining < scratchBlocks ? static_cast<uint32_t> (remaining) : scratchBlocks;
    if (!read (first, count, scratch)) return false;
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t index = first + i;
      const uint64_t left = imageBytes - index * VR_BLOCK_BYTES;
      const size_t length = left < VR_BLOCK_BYTES ? static_cast<size_t> (left) : VR_BLOCK_BYTES;
      if (!crypto.sha256 (scratch + size_t (i) * VR_BLOCK_BYTES, length, hashes + index * digestBytes)) return false;
    }
    first += count;
  }
  return true;
}
