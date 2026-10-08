#include <iostream>
#include <Windows.h>
#include <initguid.h>
#include <SetupAPI.h>
#include <vector>

#pragma comment(lib, "setupapi.lib")

#define SECTOR_SIZE 512

static const unsigned char basicDataPartitionGUID[16] = {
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
						return -1;
					}

					devicePaths.emplace_back(intBuffer->DevicePath);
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
	std::vector<BYTE> sector(SECTOR_SIZE);
	auto* buffer = sector.data();
	BOOL readSuccess = ReadFile(driveHandle, buffer, SECTOR_SIZE, &bytesRead, NULL);
	if (!readSuccess || bytesRead != SECTOR_SIZE)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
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
		return -1;
	}

	if (!std::memcmp(buffer, "EFI PART", 8))
		std::cout << "GPT header signature correct." << std::endl;
	else
	{
		CloseHandle(driveHandle);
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
	std::vector<unsigned char> entries(numofEntries * entrySize);
	readSuccess = ReadFile(driveHandle, entries.data(), numofEntries * entrySize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != numofEntries * entrySize) // Reads from LBA 2 to the last entry
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
		
		return -1;
	}

	if (entrySize < 0x80)
	{
		std::cout << "Entry size less than 128 bytes, quitting..\n";
		
		CloseHandle(driveHandle);
		return -1;
	}

	uint64_t firstLBAinSectors = 0;
	for (int entry = 0; entry < numofEntries; entry++)
	{
		size_t offset = entry * entrySize;

		if (!std::memcmp(&entries[offset], basicDataPartitionGUID, 16))
		{
				std::memcpy(&firstLBAinSectors, &entries[offset + 0x20], 8);
				break;
		}	
	}

	if (!firstLBAinSectors)
	{
		std::cout << "Failed to find NTFS boot sector\n";		
		CloseHandle(driveHandle);
		return -1;
	}

	LARGE_INTEGER largeInt;
	largeInt.QuadPart = firstLBAinSectors * SECTOR_SIZE; // File pointer points to first entry
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << GetLastError() << std::endl;		
		CloseHandle(driveHandle);
		return -1;
	}
	readSuccess = ReadFile(driveHandle, buffer, SECTOR_SIZE, &bytesRead, NULL);
	if (!readSuccess || bytesRead != SECTOR_SIZE)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);		
		return -1;
	}
	
	
	if (!std::memcmp(buffer + 0x3, "NTFS    ", 8))
		std::cout << "This is an NTFS boot sector.\n";
	else
	{
		std::cout << "Not an NTFS file system!\n";
		CloseHandle(driveHandle);
		return -1;
	}
	uint16_t bps = 0;
	uint32_t spc = 0;
	uint64_t MFTcn = 0;
	uint32_t frsSize = 0;
	std::memcpy(&bps, buffer + 0x0B, 2);
	spc = buffer[0x0D] <= 0x80 ? buffer[0x0D] : 1u << (256 - buffer[0x0D]);
	std::memcpy(&MFTcn, buffer + 0x30, 8);
	if (buffer[0x40] >= 0x80) // if it can be interpreted as negative then the value is in bytes
	{
		frsSize = 1u << (256 - buffer[0x40]);
	}
	else // the value is in clusters
	{
		frsSize = buffer[0x40] * spc * bps;
	}
	
	if (bps < 512 || spc == 0 || MFTcn == 0 || frsSize % 2 != 0)
	{
		std::cout << "BPS, SPC or MFTCn is incorrect.\n";
		CloseHandle(driveHandle);		
		return -1;
	}
	std::cout << "----------\n" << std::dec
			  << "BpS (0x0B): " << bps << "\nSpC (0x0D): " 
		      << spc 		    << "\nMaster File Table Cluster Number (0x30): "
		      << MFTcn          << "\nBytes Per File Record Segment (0x40): " 
			  << frsSize        << std::endl;
	size_t partitionOffset = firstLBAinSectors * SECTOR_SIZE;
	size_t mftOffset = partitionOffset + MFTcn * bps * spc;
	if (mftOffset % 512 != 0)
	{
		std::cout << "Master File Table address must be a multiple of 512!";
		CloseHandle(driveHandle);		
		return -1;
	}

	largeInt.QuadPart = mftOffset;  // File pointer points to Master File Table
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << GetLastError() << std::endl;		
		CloseHandle(driveHandle);
		return -1;
	}
	std::vector<BYTE> mftrec(frsSize);
	auto* pmftrec = mftrec.data();
	readSuccess = ReadFile(driveHandle, pmftrec, frsSize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != frsSize)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		CloseHandle(driveHandle);	
		return -1;
	}

	if (std::memcmp(pmftrec, "FILE", 4))
	{
		if (!std::memcmp(pmftrec, "BAAD", 4))
		{
			std::cout << "Check disk (chkdsk) ran. Quitting";
			CloseHandle(driveHandle);
			return -1;
		}
		else
		{
			std::cout << "Unknown MFT record signature encounter.";
			CloseHandle(driveHandle);
			return -1;
		}
	}
	else
	{
		std::cout << "MFT correct signature: \"FILE\" " << std::endl;
	}

	// Torn-write check and USA fixup (we check the USA for USN and compare two USNs
	// from sec1 and sec2, if they mismatch the record is corrupted, rip

	// if they match, we then replace the last 2 stamp bytes with 
	// original bytes from USA[1] and USA[2] accordingly
	// this procedure is applied every MFT record

	uint16_t USAoffset = 0;
	uint16_t USAsize = 0;
	std::memcpy(&USAoffset, pmftrec + 0x04, 2);
	std::memcpy(&USAsize, pmftrec + 0x06, 2);

	if(!USAoffset)
	{
		std::cout << "USA Offset is 0, $MFT.. Quitting"; 
		CloseHandle(driveHandle);
		return -1;
	}

	if (USAsize != (frsSize / SECTOR_SIZE) + 1)
	{
		// USA is made up of 1 stamp number and 1 entry from x sectors
		// so USA size = x + 1
		// thus we check for how many sectors are in file record segment and add 1 to it
		std::cout << "USA size mismatch that of FRS size read from NTFS boot sector, record is corrupted";
		CloseHandle(driveHandle);
		return -1;
	}
	
	auto* USA = pmftrec + USAoffset;
	for (int i = SECTOR_SIZE; i <= frsSize; i += SECTOR_SIZE)
	{
		// if they dont match at any point, break the loop
		if (std::memcmp(USA, &pmftrec[i - 2], 2) != std::memcmp(USA, &pmftrec[i- 2], 2))
		{
			std::cout << "USN don't match, torn-write detected, quitting..";
			CloseHandle(driveHandle);
			return -1;
		}
	}


	
	CloseHandle(driveHandle); 
}
