// The kernel's virtual machines, for QEMU's accelerator.
//
// SPDX-License-Identifier: MIT
#include "desktop_guest.h"
#include "memory.h"
#include <base/handle.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/guest.h>
#include <base/system/process.h>
#include <stdio.h>
#include <string.h>
#include <vms.rpc.h>
#include <x86intrin.h>

using namespace desktop;
using namespace desktop::qemu;

// The C structures are the kernel's.
#define SAME(c, member, kernel, kernelMember)                                                       \
  static_assert(offsetof(struct c, member) == offsetof(kernel, kernelMember))
static_assert(sizeof(struct desktop_registers) == sizeof(VcpuGeneralState));
SAME(desktop_registers, rdi, VcpuGeneralState, rdi);
SAME(desktop_registers, r15, VcpuGeneralState, r15);
SAME(desktop_registers, rflags, VcpuGeneralState, rflags);
static_assert(sizeof(struct desktop_segment) == sizeof(VcpuSegment));
SAME(desktop_segment, attributes, VcpuSegment, attributes);
SAME(desktop_segment, base, VcpuSegment, base);
static_assert(sizeof(struct desktop_system) == sizeof(VcpuSystemState));
SAME(desktop_system, tr, VcpuSystemState, tr);
SAME(desktop_system, idtr, VcpuSystemState, idtr);
SAME(desktop_system, cr0, VcpuSystemState, cr0);
SAME(desktop_system, pat, VcpuSystemState, pat);
SAME(desktop_system, dr7, VcpuSystemState, dr7);
SAME(desktop_system, kernel_gs_base, VcpuSystemState, kernelGsBase);
SAME(desktop_system, tsc, VcpuSystemState, timeStampCounter);
SAME(desktop_system, tsc_offset, VcpuSystemState, countOffset);
SAME(desktop_system, pdptrs, VcpuSystemState, pageDirectoryPointers);
static_assert(sizeof(struct desktop_vectors) == sizeof(VcpuVectorState));
SAME(desktop_vectors, mxcsr, VcpuVectorState, mxcsr);
SAME(desktop_vectors, ymm_high, VcpuVectorState, ymmHigh);
static_assert(sizeof(struct desktop_exit) == sizeof(VcpuExit));
SAME(desktop_exit, error, VcpuExit, error);
SAME(desktop_exit, instruction, VcpuExit, instruction);
SAME(desktop_exit, exception, VcpuExit, exception);
SAME(desktop_exit, interrupt, VcpuExit, interrupt);
SAME(desktop_exit, task_priority, VcpuExit, taskPriority);
SAME(desktop_exit, accepts, VcpuExit, accepts);
SAME(desktop_exit, exception_code, VcpuExit, exceptionCode);
SAME(desktop_exit, next_instruction, VcpuExit, nextInstruction);
SAME(desktop_exit, registers, VcpuExit, registers);
static_assert(DESKTOP_EXIT_WINDOW == static_cast<int>(VcpuExitReason::kInterruptWindow));
static_assert(DESKTOP_EXIT_INVALID_STATE == static_cast<int>(VcpuExitReason::kInvalidState));
static_assert(DESKTOP_ACCESS_STRING == kVcpuAccessString);
static_assert(DESKTOP_SET_TASK_PRIORITY == kVcpuTaskPriority);
static_assert(DESKTOP_NMI == kVcpuNonMaskable);
static_assert(DESKTOP_ERROR_ACCESS_DENIED == static_cast<int>(SystemCallError::kAccessDenied));
static_assert(DESKTOP_ERROR_FAULT == static_cast<int>(SystemCallError::kFault));
static_assert(DESKTOP_ERROR_INVALID == static_cast<int>(SystemCallError::kInvalid));
static_assert(DESKTOP_ACCEPTS_NMI == kVcpuAcceptsNonMaskable);

namespace {
GuestHandle Guest;
VmarHandle Memory;

int failed(SystemCallError error) { return static_cast<int>(error); }

VcpuHandle processor(desktop_vcpu vcpu) { return VcpuHandle(vcpu); }
} // namespace

bool desktop_guest_create(char *message, size_t size) {
  auto refuse = [&](const char *why) {
    snprintf(message, size, "%s", why);
    return false;
  };

  ProcessHandle payer;
  if (base::handleDuplicate(kCurrentProcess, ProcessRights::kCharge | ProcessRights::kTransfer,
                            &payer) != SystemCallError::kSuccess) {
    return refuse("there is no memory for it");
  }
  auto opened = base::openService("vms.guests");
  if (!opened.ok()) {
    (void)base::handleClose(payer);
    return refuse("this program may not run virtual machines");
  }

  base::rpc::Client transport(opened.handles.service.take(), rpc::Guests::kInterfaceId);
  rpc::Guests::Client service(transport);
  auto request = service.createRequest();
  request.handles.payer = base::Process(payer);
  request.setOptions(kGuestMonitorInterrupts);
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return refuse("the service that creates virtual machines did not answer");
  }

  auto status = static_cast<SystemCallError>(answer.results().getStatus());
  if (status == SystemCallError::kNoCall) {
    return refuse("this computer cannot run virtual machines, or its firmware has them turned off");
  }
  if (status != SystemCallError::kSuccess) {
    snprintf(message, size, "the kernel refused it with error %d", failed(status));
    return false;
  }
  Guest = GuestHandle(static_cast<uint64_t>(answer.handles.guest.release()));
  Memory = answer.handles.memory.release();
  return true;
}

int desktop_guest_map(uint64_t address, const void *memory, uint64_t size, bool writable) {
  VmarMapRequest request = {};
  if (!findMemory(memory, size, request.pageset, request.pagesetOffset)) {
    return failed(SystemCallError::kNotFound);
  }
  request.vmar = Memory;
  request.requestedStart = address;
  request.size = size;
  request.protection =
      writable ? MemoryPermissions::kReadWriteExecute : MemoryPermissions::kReadExecute;
  request.maximumProtection = MemoryPermissions::kReadWriteExecute;
  request.cache = MemoryCache::kWriteBack;
  uintptr_t start;
  return failed(base::vmarMap(&request, &start));
}

int desktop_guest_unmap(uint64_t address, uint64_t size) {
  return failed(base::vmarFree(Memory, address, size));
}

int desktop_guest_protect(uint64_t address, uint64_t size, bool writable) {
  return failed(base::vmarProtect(Memory, address, size,
                                  writable ? MemoryPermissions::kReadWriteExecute
                                           : MemoryPermissions::kReadExecute));
}

uint32_t desktop_tsc_rate(void) {
  desktop::PagesetHandle page;
  if (base::clockPage(&page) != desktop::SystemCallError::kSuccess) {
    return 0;
  }
  uint32_t rate = 0;
  uintptr_t start = 0;
  desktop::VmarHandle window;
  if (base::vmarReserve(desktop::kCurrentAddressSpace, 4096, 0, &start, &window) ==
      desktop::SystemCallError::kSuccess) {
    desktop::VmarMapRequest request = {};
    request.vmar = window;
    request.requestedStart = start;
    request.size = 4096;
    request.protection = request.maximumProtection = desktop::MemoryPermissions::kRead;
    request.cache = desktop::MemoryCache::kWriteBack;
    request.pageset = page;
    if (base::vmarMap(&request, &start) == desktop::SystemCallError::kSuccess) {
      auto clock = reinterpret_cast<const desktop::ClockPage *>(start);
      rate = static_cast<uint32_t>(clock->ticksPerMicrosecond * 1000);
    }
    (void)base::handleClose(window);
  }
  (void)base::handleClose(page);
  return rate;
}

int desktop_vcpu_create(uint32_t number, desktop_vcpu *vcpu) {
  VcpuHandle created;
  auto error = base::vcpuCreate(Guest, number, &created);
  *vcpu = static_cast<uint64_t>(created);
  return failed(error);
}

void desktop_vcpu_destroy(desktop_vcpu vcpu) { (void)base::handleClose(processor(vcpu)); }

int desktop_vcpu_run(desktop_vcpu vcpu, struct desktop_exit *exit) {
  return failed(base::vcpuRun(processor(vcpu), reinterpret_cast<VcpuExit *>(exit)));
}

void desktop_vcpu_kick(desktop_vcpu vcpu) { (void)base::vcpuKick(processor(vcpu)); }

int desktop_vcpu_read_registers(desktop_vcpu vcpu, struct desktop_registers *registers) {
  return failed(
      base::vcpuReadState(processor(vcpu), VcpuStateKind::kGeneral, registers, sizeof(*registers)));
}

int desktop_vcpu_read_system(desktop_vcpu vcpu, struct desktop_system *system) {
  return failed(base::vcpuReadState(processor(vcpu), VcpuStateKind::kSystem, system, sizeof(*system)));
}

int desktop_vcpu_write_system(desktop_vcpu vcpu, const struct desktop_system *system) {
  return failed(
      base::vcpuWriteState(processor(vcpu), VcpuStateKind::kSystem, system, sizeof(*system)));
}

int desktop_vcpu_read_vectors(desktop_vcpu vcpu, struct desktop_vectors *vectors) {
  return failed(
      base::vcpuReadState(processor(vcpu), VcpuStateKind::kVector, vectors, sizeof(*vectors)));
}

int desktop_vcpu_write_vectors(desktop_vcpu vcpu, const struct desktop_vectors *vectors) {
  return failed(
      base::vcpuWriteState(processor(vcpu), VcpuStateKind::kVector, vectors, sizeof(*vectors)));
}

int desktop_vcpu_clear_events(desktop_vcpu vcpu) {
  VcpuInterruptState state = {};
  return failed(
      base::vcpuWriteState(processor(vcpu), VcpuStateKind::kInterrupts, &state, sizeof(state)));
}
