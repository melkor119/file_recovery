#include <Windows.h>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "disk.h"
#include "gpt.h"
#include "ntfs.h"
#include "report.h"
#include "util.h"
#include "timer.h"	

int main()
{
	const auto devicePaths = EnumerateDisks();
	if (!devicePaths)
		return -1;

	std::ostringstream oss;
	ScanStats total;
	size_t volumesScanned = 0;
	const std::vector<VolumeLocation> volumeLocations = GetVolumeLocations();

	Timer timer;
	for (const auto& devicePath : *devicePaths)
	{
		HANDLE driveHandle = CreateFileW(
			devicePath.c_str(),
			GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE,
			NULL,
			OPEN_EXISTING,
			0,
			NULL);

		if (driveHandle == INVALID_HANDLE_VALUE)
		{
			std::cout << "Failed to open drive, Error: " << std::dec << GetLastError() << std::endl;
			continue;
		}

		const uint32_t sectorSize = GetSectorSize(driveHandle);
		const std::optional<DWORD> diskNumber = GetDiskNumber(driveHandle);

		const std::string diskModel = GetDiskModel(driveHandle);
		std::string diskLabel = diskNumber ? "Disk " + std::to_string(*diskNumber) : "Disk ?";
		if (!diskModel.empty())
			diskLabel += " (" + diskModel + ")";

		std::cout << "Drive opened successfully!" << std::endl;

		const auto partitions = ReadBasicDataPartitions(driveHandle, sectorSize);
		if (!partitions)
		{
			CloseHandle(driveHandle);
			continue;
		}

		if (partitions->empty())
			std::cout << "Failed to find a basic data partition on this disk\n";

		for (const uint64_t firstLBAinSectors : *partitions)
		{
			const uint64_t partitionOffset = firstLBAinSectors * sectorSize;
			const std::wstring drivePrefix = FindDrivePrefix(volumeLocations, diskNumber, partitionOffset);
			const std::string driveLabel = drivePrefix.empty() ? "(no letter)" : ToUtf8(drivePrefix);

			std::cout << "==========\nScanning " << driveLabel << " | " << diskLabel
				<< " | Partition LBA: " << std::dec << firstLBAinSectors << std::endl;

			oss << "===== Drive: " << driveLabel << " | " << diskLabel
				<< " | Partition LBA: " << firstLBAinSectors << " =====\n";

			if (ScanVolume(driveHandle, partitionOffset, sectorSize, drivePrefix, oss, total))
				volumesScanned++;
			else
				oss << "(scan failed)\n";

			oss << "\n";
		}

		CloseHandle(driveHandle);
	}

	const float elapsedTime = timer.Mark();

	if (volumesScanned == 0)
	{
		std::cout << "No NTFS volume could be scanned.\n";
		return -1;
	}

	std::string ssbuff = oss.str();
	std::cout << "Finished sorting, traversing deleted records and paths were created.\n" 
		      << "Now, select where you want to store the information at.\n";

	Sleep(2000);

	if (auto path = getPath())
		WriteReport(*path, ssbuff);

	std::cout << std::dec << "\nVolumes scanned: " << volumesScanned
		<< "  Records kept: " << total.kept
		<< "  Deleted entries: " << total.deleted
		<< "  Full paths: " << total.resolved
		<< "  Unresolved: " << total.unresolved << '\n';

	std::cout << "The whole scan took: " << elapsedTime << " (ms)" << std::endl;

	return 0;
}