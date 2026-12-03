#pragma once

#include <Windows.h>
#include <cstdint>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "ntfs_structs.h"

struct FileNameEntry
{
	std::wstring name;
	uint64_t parentRef = 0;   // raw 64-bit reference; split with RefRecord / RefSequence
	uint8_t nameSpace = 0;
};

struct File
{
	uint64_t recordNumber = 0;
	uint16_t sequenceNumber = 0;
	bool inUse = false;
	bool isDirectory = false;
	std::vector<FileNameEntry> names;
};

using FileMap = std::unordered_map<uint64_t, File>;

struct ScanStats
{
	size_t kept = 0;
	size_t deleted = 0;
	size_t resolved = 0;
	size_t unresolved = 0;
};

bool USAfixup(BYTE* pRec, uint32_t recordSize);
bool ParseFileName(const BYTE* attr, FileNameEntry& out);
bool ScanVolume(HANDLE driveHandle, uint64_t partitionOffset, uint32_t diskSectorSize,
	const std::wstring& drivePrefix, std::ostringstream& oss, ScanStats& total);
