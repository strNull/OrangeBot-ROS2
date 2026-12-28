#pragma once
#include <cstddef>
#include <cstdint>
namespace mic_smoke {
constexpr uint32_t kRate = 16000;
constexpr uint32_t kDiscardFrames = 8192;
constexpr uint32_t kCaptureFrames = 32000;
constexpr size_t kPcmBytes = kCaptureFrames * 2;
constexpr uint32_t kRawFrames = 64;
constexpr size_t kRawBytes = kRawFrames * 8;
constexpr uint32_t kDmaCount = 6, kDmaFrames = 256;
constexpr size_t kDmaBlockBytes = kDmaFrames * 8;
constexpr size_t kDmaBytes = kDmaCount * kDmaBlockBytes;
// At 100Hz, a 2-tick wait can expire in ~10ms, before the next 16ms DMA EOF.
constexpr uint32_t kCaptureBudgetMs = 4000, kReadTimeoutMs = 40;
constexpr uint32_t kExportBudgetMs = 20000;
constexpr size_t kExportChunk = 128;
} // namespace mic_smoke
