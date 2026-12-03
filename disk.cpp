#include <Windows.h>
#include <initguid.h>
#include <SetupAPI.h>

#include "disk.h"
#include "util.h"

#include <cstring>
#include <iostream>

#pragma comment(lib, "setupapi.lib")

std::optional<std::vector<std::wstring>> EnumerateDisks()
{
	std::vector<std::wstring> devicePaths;
	HDEVINFO Info = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (Info == INVALID_HANDLE_VALUE)
	{
		std::cout << "Error: " << GetLastError() << std::endl;
		return std::nullopt;
	}

	for (DWORD index = 0; ; index++)
	{
		SP_DEVICE_INTERFACE_DATA interfaceData;
		interfaceData.cbSize = sizeof(SP_DEVICE_INTERFACE_DATA);

		if (!SetupDiEnumDeviceInterfaces(Info, NULL, &GUID_DEVINTERFACE_DISK, index, &interfaceData))
		{
			if (GetLastError() == ERROR_NO_MORE_ITEMS)
				break;
			else
			{
				std::cout << "Unexpected error occurrence: " << GetLastError() << std::endl;
				break;
			}
		}

		DWORD reqSize = 0;
		if (!SetupDiGetDeviceInterfaceDetailW(Info, &interfaceData, NULL, 0, &reqSize, NULL))
		{
			if (GetLastError() == ERROR_INSUFFICIENT_BUFFER)
			{
				std::vector<BYTE> allocBytes(reqSize);
				auto* intBuffer = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(allocBytes.data());
				intBuffer->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);


				if (!SetupDiGetDeviceInterfaceDetailW(Info, &interfaceData, intBuffer, reqSize, &reqSize, NULL))
				{
					std::cout << "Error occurred retrieving device path, error: " << GetLastError() << std::endl;
					SetupDiDestroyDeviceInfoList(Info);
					return std::nullopt;
				}

				devicePaths.emplace_back(intBuffer->DevicePath);
			}
		}

	}

	SetupDiDestroyDeviceInfoList(Info);
	return devicePaths;
}

uint32_t GetSectorSize(HANDLE driveHandle)
{
	uint32_t sectorSize = 512;
	DISK_GEOMETRY geometry{};
	DWORD ioBytes = 0;
	if (DeviceIoControl(driveHandle, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0,
		&geometry, sizeof(geometry), &ioBytes, NULL) && geometry.BytesPerSector >= 512)
		sectorSize = geometry.BytesPerSector;
	return sectorSize;
}

std::optional<DWORD> GetDiskNumber(HANDLE driveHandle)
{
	STORAGE_DEVICE_NUMBER deviceNumber{};
	DWORD ioBytes = 0;
	if (DeviceIoControl(driveHandle, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
		&deviceNumber, sizeof(deviceNumber), &ioBytes, NULL))
		return deviceNumber.DeviceNumber;
	return std::nullopt;
}

std::string GetDiskModel(HANDLE driveHandle)
{
	STORAGE_PROPERTY_QUERY query{};
	query.PropertyId = StorageDeviceProperty;
	query.QueryType = PropertyStandardQuery;

	STORAGE_DESCRIPTOR_HEADER header{};
	DWORD returned = 0;
	if (!DeviceIoControl(driveHandle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
		&header, sizeof(header), &returned, NULL) || header.Size < sizeof(STORAGE_DEVICE_DESCRIPTOR))
		return {};

	std::vector<BYTE> descBuffer(header.Size);
	if (!DeviceIoControl(driveHandle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
		descBuffer.data(), static_cast<DWORD>(descBuffer.size()), &returned, NULL))
		return {};

	const auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(descBuffer.data());

	auto readField = [&](DWORD offset) -> std::string
	{
		if (offset == 0 || offset >= descBuffer.size())
			return {};
		const char* begin = reinterpret_cast<const char*>(descBuffer.data() + offset);
		const size_t maxLen = descBuffer.size() - offset;
		return TrimSpaces(std::string(begin, strnlen(begin, maxLen)));
	};

	const std::string vendor = readField(desc->VendorIdOffset);
	const std::string product = readField(desc->ProductIdOffset);

	if (vendor.empty()) return product;
	if (product.empty()) return vendor;
	if (product.rfind(vendor, 0) == 0) return product;
	return vendor + " " + product;
}

std::vector<VolumeLocation> GetVolumeLocations()
{
	std::vector<VolumeLocation> locations;
	DWORD drives = GetLogicalDrives();

	for (int i = 0; i < 26; i++)
	{
		if (!(drives & (1u << i)))
			continue;

		wchar_t letter = static_cast<wchar_t>(L'A' + i);
		std::wstring volumePath = L"\\\\.\\";
		volumePath += letter;
		volumePath += L':';

		HANDLE hVolume = CreateFileW(volumePath.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
			NULL, OPEN_EXISTING, 0, NULL);
		if (hVolume == INVALID_HANDLE_VALUE)
			continue;

		std::vector<BYTE> extentBuffer(sizeof(VOLUME_DISK_EXTENTS) + 15 * sizeof(DISK_EXTENT));
		DWORD returned = 0;
		if (DeviceIoControl(hVolume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0,
			extentBuffer.data(), static_cast<DWORD>(extentBuffer.size()), &returned, NULL))
		{
			auto* extents = reinterpret_cast<VOLUME_DISK_EXTENTS*>(extentBuffer.data());
			for (DWORD e = 0; e < extents->NumberOfDiskExtents; e++)
			{
				locations.push_back({
					extents->Extents[e].DiskNumber,
					static_cast<uint64_t>(extents->Extents[e].StartingOffset.QuadPart),
					letter });
			}
		}
		CloseHandle(hVolume);
	}

	return locations;
}

std::wstring FindDrivePrefix(const std::vector<VolumeLocation>& locations,
	std::optional<DWORD> diskNumber, uint64_t partitionOffset)
{
	if (!diskNumber)
		return {};

	for (const auto& loc : locations)
	{
		if (loc.diskNumber == *diskNumber && loc.startingOffset == partitionOffset)
			return std::wstring(1, loc.letter) + L':';
	}
	return {};
}
