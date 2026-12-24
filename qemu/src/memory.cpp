// Memory a guest can map: pagesets, by the address each is mapped at here.
//
// SPDX-License-Identifier: MIT
#include "memory.h"
#include "desktop_guest.h"
#include <base/system/process.h>
#include <iterator>
#include <map>
#include <mutex>

namespace desktop::qemu {
namespace {
// A guest's memory is mapped in blocks of this where both addresses allow.
constexpr size_t kBlock = 2 * 1024 * 1024;

struct Block {
  size_t size;
  PagesetHandle pages;
  VmarHandle window;
};

std::mutex Lock;
std::map<uintptr_t, Block> Blocks;
} // namespace

bool findMemory(const void *memory, size_t size, PagesetHandle &pages, size_t &offset) {
  auto address = reinterpret_cast<uintptr_t>(memory);
  std::lock_guard held(Lock);
  auto after = Blocks.upper_bound(address);
  if (after == Blocks.begin()) {
    return false;
  }
  auto &[start, block] = *std::prev(after);
  offset = address - start;
  if ((offset > block.size) || (size > block.size - offset)) {
    return false;
  }
  pages = block.pages;
  return true;
}
} // namespace desktop::qemu

using namespace desktop;
using namespace desktop::qemu;

void *desktop_memory_allocate(size_t size) {
  Block block = {.size = size, .pages = {}, .window = {}};
  if (base::pagesetCreate(size, 0, &block.pages) != SystemCallError::kSuccess) {
    return nullptr;
  }

  uintptr_t address = 0;
  if ((base::pagesetAlloc(block.pages, 0, size) == SystemCallError::kSuccess) &&
      (base::vmarReserve(kCurrentAddressSpace, size, kBlock, &address, &block.window) ==
       SystemCallError::kSuccess)) {
    VmarMapRequest request = {};
    request.vmar = block.window;
    request.requestedStart = address;
    request.size = size;
    request.protection = request.maximumProtection = MemoryPermissions::kReadWrite;
    request.cache = MemoryCache::kWriteBack;
    request.pageset = block.pages;
    if (base::vmarMap(&request, &address) == SystemCallError::kSuccess) {
      std::lock_guard held(Lock);
      Blocks[address] = block;
      return reinterpret_cast<void *>(address);
    }
    (void)base::handleClose(block.window);
  }
  (void)base::handleClose(block.pages);
  return nullptr;
}

void desktop_memory_free(void *memory, size_t) {
  std::lock_guard held(Lock);
  auto found = Blocks.find(reinterpret_cast<uintptr_t>(memory));
  if (found != Blocks.end()) {
    (void)base::handleClose(found->second.window);
    (void)base::handleClose(found->second.pages);
    Blocks.erase(found);
  }
}

bool desktop_memory_discard(void *memory, size_t size) {
  PagesetHandle pages;
  size_t offset;
  return findMemory(memory, size, pages, offset) &&
         (base::pagesetDiscard(pages, offset, size) == SystemCallError::kSuccess);
}
