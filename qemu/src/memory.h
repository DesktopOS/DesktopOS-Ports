// SPDX-License-Identifier: MIT
#pragma once
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <stddef.h>

namespace desktop::qemu {
// Finds the pageset desktop_memory_allocate mapped `size` bytes at `memory` from.
bool findMemory(const void *memory, size_t size, PagesetHandle &pages, size_t &offset);
} // namespace desktop::qemu
