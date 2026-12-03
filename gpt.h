#pragma once

#include <Windows.h>
#include <cstdint>
#include <optional>
#include <vector>

std::optional<std::vector<uint64_t>> ReadBasicDataPartitions(HANDLE driveHandle, uint32_t sectorSize);
