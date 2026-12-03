#include "gpt.h"

#include <cstring>
#include <iostream>

static const unsigned char basicDataPartitionGUID[16] = {
	0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
	0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

std::optional<std::vector<uint64_t>> ReadBasicDataPartitions(HANDLE driveHandle, uint32_t sectorSize)
{
	DWORD bytesRead = 0;
	std::vector<BYTE> sector(sectorSize);
	auto* buffer = sector.data();

	LARGE_INTEGER largeInt;
	largeInt.QuadPart = 0;
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << std::dec << GetLastError() << std::endl;
		return std::nullopt;
	}

	BOOL readSuccess = ReadFile(driveHandle, buffer, sectorSize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != sectorSize)
	{
		std::cout << "ReadFile failed! Error " << std::dec << GetLastError() << std::endl;
		return std::nullopt;
	}

	unsigned char sig1 = buffer[510]; // 0x55
	unsigned char sig2 = buffer[511]; // 0xAA
	std::cout << "Signature bytes: " << std::hex << std::uppercase
		<< static_cast<int>(sig1) << ' '
		<< static_cast<int>(sig2) << std::endl;
	if (sig1 == 0x55 && sig2 == 0xAA) { std::cout << "Valid signature.\n"; }
	else {
		std::cout << "Signature fail, skipping disk.." << std::endl;
		return std::nullopt;
	}

	for (int i = 0; i < 4; i++)
	{
		std::cout << "Boot flag: " << std::hex << std::uppercase <<
			static_cast<int>(buffer[446 + i * 16]) <<
			" Partition type: " << static_cast<int>(buffer[446 + i * 16 + 4]) << std::endl;
	}

	if (static_cast<int>(buffer[450]) == 0xEE)
	{
		std::cout << "Partition type is GPT (GUID Partition Table)" << std::endl;
	}

	readSuccess = ReadFile(driveHandle, buffer, sectorSize, &bytesRead, NULL);

	if (!readSuccess || bytesRead != sectorSize)
	{
		std::cout << "ReadFile failed! Error " << std::dec << GetLastError() << std::endl;
		return std::nullopt;
	}

	if (!std::memcmp(buffer, "EFI PART", 8))
		std::cout << "GPT header signature correct." << std::endl;
	else
	{
		std::cout << "GPT header not found, skipping disk.\n";
		return std::nullopt;
	}
	uint64_t entryArrayLBA;
	uint32_t numofEntries, entrySize;
	std::memcpy(&entryArrayLBA, buffer + 0x48, sizeof(uint64_t));
	std::memcpy(&numofEntries, buffer + 0x50, sizeof(uint32_t));
	std::memcpy(&entrySize, buffer + 0x54, sizeof(uint32_t));
	std::cout << "Entry array LBA: " << std::hex << entryArrayLBA << " Number of entries: 0x" << numofEntries
		<< " Entry size: 0x" << entrySize << std::dec << std::endl;

	if (entrySize < 0x80)
	{
		std::cout << "Entry size less than 128 bytes, skipping disk..\n";
		return std::nullopt;
	}

	const size_t entriesBytes = static_cast<size_t>(numofEntries) * entrySize;
	const size_t entriesReadBytes = (entriesBytes + sectorSize - 1) / sectorSize * sectorSize;
	std::vector<unsigned char> entries(entriesReadBytes);

	largeInt.QuadPart = entryArrayLBA * sectorSize;
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << GetLastError() << std::endl;
		return std::nullopt;
	}

	readSuccess = ReadFile(driveHandle, entries.data(), static_cast<DWORD>(entriesReadBytes), &bytesRead, NULL);
	if (!readSuccess || bytesRead != entriesReadBytes)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		return std::nullopt;
	}

	std::vector<uint64_t> partitions;
	for (uint32_t entry = 0; entry < numofEntries; entry++)
	{
		size_t offset = static_cast<size_t>(entry) * entrySize;

		if (std::memcmp(&entries[offset], basicDataPartitionGUID, 16))
			continue;

		uint64_t firstLBAinSectors = 0;
		std::memcpy(&firstLBAinSectors, &entries[offset + 0x20], 8);
		if (!firstLBAinSectors)
			continue;

		partitions.push_back(firstLBAinSectors);
	}

	return partitions;
}
