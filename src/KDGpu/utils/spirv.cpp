/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#include "spirv.h"

#include <KDGpu/utils/logging.h>

#include <cstring>
#include <fstream>
#include <limits>

namespace KDGpu {

std::optional<std::vector<uint32_t>> spirvFromBytes(std::span<const uint8_t> bytes)
{
    // SPIR-V is a stream of 32-bit words. Never copy a partial trailing word: that would
    // write past the end of the destination buffer.
    if (bytes.size() < sizeof(uint32_t) || bytes.size() % sizeof(uint32_t) != 0) {
        SPDLOG_LOGGER_ERROR(Logger::logger(), "Invalid SPIR-V: size {} is not a non-zero multiple of 4 bytes", bytes.size());
        return std::nullopt;
    }

    std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
    std::memcpy(words.data(), bytes.data(), words.size() * sizeof(uint32_t));

    if (words.front() != SpirvMagicNumber) {
        SPDLOG_LOGGER_ERROR(Logger::logger(), "Invalid SPIR-V: bad magic number {:#010x}", words.front());
        return std::nullopt;
    }

    return words;
}

std::optional<std::vector<uint32_t>> spirvFromBytes(const void *data, size_t byteSize)
{
    if (data == nullptr && byteSize != 0) {
        SPDLOG_LOGGER_ERROR(Logger::logger(), "Invalid SPIR-V: null data pointer");
        return std::nullopt;
    }
    return spirvFromBytes(std::span<const uint8_t>(static_cast<const uint8_t *>(data), byteSize));
}

std::optional<std::vector<uint32_t>> readSpirvFile(const std::string &path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        SPDLOG_LOGGER_ERROR(Logger::logger(), "Failed to open SPIR-V file {}", path);
        return std::nullopt;
    }

    const std::streamoff fileSize = file.tellg();
    if (fileSize < 0 || static_cast<uint64_t>(fileSize) > std::numeric_limits<size_t>::max()) {
        SPDLOG_LOGGER_ERROR(Logger::logger(), "Failed to determine size of SPIR-V file {}", path);
        return std::nullopt;
    }

    std::vector<uint8_t> bytes(static_cast<size_t>(fileSize));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        SPDLOG_LOGGER_ERROR(Logger::logger(), "Failed to read SPIR-V file {}", path);
        return std::nullopt;
    }

    std::optional<std::vector<uint32_t>> words = spirvFromBytes(bytes);
    if (!words)
        SPDLOG_LOGGER_ERROR(Logger::logger(), "SPIR-V file {} does not contain valid SPIR-V", path);
    return words;
}

} // namespace KDGpu
