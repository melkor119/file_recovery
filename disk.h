#pragma once

#include <Windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct VolumeLocation
{
	DWORD diskNumber = 0;
	uint64_t startingOffset = 0;
	wchar_t letter = 0;
};

std::optional<std::vector<std::wstring>> EnumerateDisks();
uint32_t GetSectorSize(HANDLE driveHandle);
std::optional<DWORD> GetDiskNumber(HANDLE driveHandle);
std::string GetDiskModel(HANDLE driveHandle);
std::vector<VolumeLocation> GetVolumeLocations();
std::wstring FindDrivePrefix(const std::vector<VolumeLocation>& locations,
	std::optional<DWORD> diskNumber, uint64_t partitionOffset);
