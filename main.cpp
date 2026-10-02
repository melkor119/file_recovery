#include <iostream>
#include <Windows.h>
#include <initguid.h>
#include <SetupAPI.h>
#include <vector>

#pragma comment(lib, "setupapi.lib")

#define SECTOR_SIZE 512

unsigned char basicDataPartitionGUID[16] = {
	0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
	0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

int main()

{
	std::vector<std::wstring> devicePaths;
	HDEVINFO Info = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (Info == INVALID_HANDLE_VALUE)
	{
		std::cout << "Error: " << GetLastError() << std::endl;
		return -1;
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

		SP_DEVINFO_DATA devData = {0};
		devData.cbSize = sizeof(SP_DEVINFO_DATA);
		DWORD reqSize = 1;
		if (!SetupDiGetDeviceInterfaceDetailW(Info, &interfaceData, NULL, 0, &reqSize, &devData))
		{
			if (GetLastError() == ERROR_INSUFFICIENT_BUFFER)
			{
				BYTE* allocBytes = new BYTE[reqSize];
				auto* intBuffer = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(allocBytes);
				intBuffer->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
				

				if (!SetupDiGetDeviceInterfaceDetailW(Info, &interfaceData, intBuffer, reqSize, &reqSize, &devData))
				{
					std::cout << "Error occurred retrieving device path, error: " << GetLastError() << std::endl;
					delete[] allocBytes;
					return -1;
				}

				devicePaths.emplace_back(intBuffer->DevicePath);
				delete[] allocBytes;
			}
		}
		
	}

	SetupDiDestroyDeviceInfoList(Info);

	HANDLE driveHandle = CreateFileW(
	devicePaths[0].c_str(),
	GENERIC_READ,
	FILE_SHARE_READ | FILE_SHARE_WRITE,
	NULL,
	OPEN_EXISTING,
	0,
	NULL);

	if (driveHandle == INVALID_HANDLE_VALUE)
	{
		std::cout << "Failed to open drive, Error: " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
		return -1;
	}

	DWORD bytesRead = 0;

	std::cout << "Drive opened successfully!" << std::endl;
	unsigned char* buffer = new unsigned char[SECTOR_SIZE];
	BOOL readSuccess = ReadFile(driveHandle, buffer, SECTOR_SIZE, &bytesRead, NULL);
	if (!readSuccess || bytesRead != SECTOR_SIZE)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
		delete[] buffer;
		return -1;
	}
	
	unsigned char sig1 = buffer[510]; // 0x55
	unsigned char sig2 = buffer[511]; // 0xAA
	std::cout << "Signature bytes: " << std::hex << std::uppercase 
		<< static_cast<int>(sig1) << ' '
		<< static_cast<int>(sig2) << std::endl;
	if (sig1 == 0x55 && sig2 == 0xAA) { std::cout << "Valid signature.\n"; }
	else {
		std::cout << "Signature fail, quitting.." << std::endl; 
		CloseHandle(driveHandle); 
		delete[] buffer;
		return -1;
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

	readSuccess = ReadFile(driveHandle, buffer, SECTOR_SIZE, &bytesRead, NULL);
	if (!readSuccess || bytesRead != SECTOR_SIZE)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
		delete[] buffer;
		return -1;
	}

	if (!std::memcmp(buffer, "EFI PART", 8))
		std::cout << "GPT header signature correct." << std::endl;
	else
	{
		delete[] buffer;
		return -1;
	}

	uint64_t entryArrayLBA;
	uint32_t numofEntries, entrySize;
	std::memcpy(&entryArrayLBA, buffer + 0x48, sizeof(uint64_t));
	std::memcpy(&numofEntries, buffer + 0x50, sizeof(uint32_t));
	std::memcpy(&entrySize, buffer + 0x54, sizeof(uint32_t));
	std::cout << "Entry array LBA: " << std::hex << entryArrayLBA << " Number of entries: 0x" << numofEntries
		<< " Entry size: 0x" << entrySize << std::endl;
	if (entryArrayLBA == 2)
		std::cout << "No setfilepointer required, we're continuing where we left off.." << std::endl;
	unsigned char* entries = new unsigned char[numofEntries * entrySize];
	readSuccess = ReadFile(driveHandle, entries, numofEntries * entrySize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != numofEntries * entrySize) // Reads from LBA 2 to the last entry
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
		delete[] entries;
		delete[] buffer;
		return -1;
	}


	uint64_t firstLBA;
	for (int entry = 0; entry < numofEntries; entry++)
	{
		size_t offset = entry * entrySize;
		bool isZero = true;
		for (int i = 0; i < 16; i++)
		{
			if (entries[i + offset] != 0)
			{
				isZero = false;
			}
		}
		if (!isZero)
		{
			if (!std::memcmp(&entries[offset], basicDataPartitionGUID, 16))
			{
				std::memcpy(&firstLBA, &entries[offset + 0x20], 8);
				break;
			}
		}
	}

	std::cout << std::hex << firstLBA*512/1024 << std::endl;


	delete[] entries;
	delete[] buffer;
	CloseHandle(driveHandle); 
}
