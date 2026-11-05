/*
  This file is part of KDGpu.

  SPDX-FileCopyrightText: 2026 Klarälvdalens Datakonsult AB, a KDAB Group company <info@kdab.com>

  SPDX-License-Identifier: MIT

  Contact KDAB at <info@kdab.com> for commercial licensing options.
*/

#pragma once

#include <KDGpu/kdgpu_export.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace KDGpu {

/**
    \addtogroup public
    @{
*/

/*!
    \brief SPIR-V magic number, the first 32-bit word of every SPIR-V module.
 */
inline constexpr uint32_t SpirvMagicNumber = 0x07230203;

/*!
    \brief Converts raw bytes into SPIR-V words suitable for Device::createShaderModule().

    The data is validated before being copied: it must be non empty, its size must be a
    multiple of 4 bytes and it must start with the SPIR-V magic number (in host byte order).

    \return the SPIR-V words, or std::nullopt if \a bytes is not valid SPIR-V. Errors are
    reported through the KDGpu logger.
 */
KDGPU_EXPORT std::optional<std::vector<uint32_t>> spirvFromBytes(std::span<const uint8_t> bytes);

/*!
    \overload
 */
KDGPU_EXPORT std::optional<std::vector<uint32_t>> spirvFromBytes(const void *data, size_t byteSize);

/*!
    \brief Reads a SPIR-V binary file from disk.

    The file content is validated with spirvFromBytes().

    \return the SPIR-V words, or std::nullopt if the file could not be read or does not
    contain valid SPIR-V. Errors are reported through the KDGpu logger.
 */
KDGPU_EXPORT std::optional<std::vector<uint32_t>> readSpirvFile(const std::string &path);

/*! @} */

} // namespace KDGpu
