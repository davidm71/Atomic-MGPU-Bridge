/*
 * Shared contract between "ReShade - Atomic MGPU Edition" (RS691-9 or newer)
 * and the Atomic MGPU Bridge add-on (LR218 or newer).
 *
 * THIS FILE IS IDENTICAL IN BOTH PROJECTS (ReShade: source/, add-on: src/).
 * Change it in both, and raise MGPU_RF_VERSION when the meaning changes.
 *
 * What it is: the add-on marks ITS OWN secondary runtime (the neural picture)
 * by setting that runtime's private data MGPU_RF_GUID to the address of one
 * block. ReShade then knows which runtime it is and whether to draw.
 *
 * LIFETIME: the block is allocated once from the process heap and is NEVER
 * freed - not at runtime destroy, not at add-on unload. So a reader can never
 * hold a dangling pointer, whatever the order of reset, resize, unload, device
 * removal or exit. (Clearing the private data is not enough on its own: a
 * present may already have read the pointer. Nor can magic/version detect a
 * dangling pointer - reading them would itself be the bad access.)
 *
 * PUBLICATION: magic and version are written before the address is published
 * and never change. Only `bits` changes, atomically, at any time, any thread.
 *
 * PRIVATE DATA: ReShade's private data map has no lock. The add-on sets the
 * entry only inside init_effect_runtime and removes it only inside
 * destroy_effect_runtime, both raised by ReShade on the thread that creates,
 * resizes or releases that swap chain. ReShade reads it once, right after
 * init_effect_runtime, and keeps the pointer - no lookup while presenting.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

struct mgpu_runtime_flags
{
	uint32_t magic;             // MGPU_RF_MAGIC
	uint32_t version;           // MGPU_RF_VERSION
	std::atomic<uint32_t> bits; // MGPU_RF_WANT_GUI | MGPU_RF_FEEDING
};

static constexpr uint32_t MGPU_RF_MAGIC = 0x5550474Du; // 'MGPU'
// 1 = the unreleased first draft (block in the add-on's own image, not safe across an unload): refused.
static constexpr uint32_t MGPU_RF_VERSION = 2u;
static constexpr uint32_t MGPU_RF_WANT_GUI = 1u; // the add-on has something to draw on this runtime
static constexpr uint32_t MGPU_RF_FEEDING = 2u;  // the add-on feeds this runtime's ImGui input itself
// {7B3E2D19-6A4C-4F85-9E21-C8D4A0B6F371}
static constexpr uint8_t MGPU_RF_GUID[16] = {
	0x19, 0x2D, 0x3E, 0x7B, 0x4C, 0x6A, 0x85, 0x4F, 0x9E, 0x21, 0xC8, 0xD4, 0xA0, 0xB6, 0xF3, 0x71 };

static_assert(std::is_standard_layout<mgpu_runtime_flags>::value, "shared block must be standard layout");
static_assert(sizeof(std::atomic<uint32_t>) == 4 && std::atomic<uint32_t>::is_always_lock_free, "bits must be a plain lock-free 32-bit word");
static_assert(sizeof(mgpu_runtime_flags) == 12 && alignof(mgpu_runtime_flags) == 4, "shared block layout changed");
static_assert(offsetof(mgpu_runtime_flags, magic) == 0 && offsetof(mgpu_runtime_flags, version) == 4 && offsetof(mgpu_runtime_flags, bits) == 8, "shared block layout changed");
