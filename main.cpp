#include <iostream>
#include <Windows.h>
#include <initguid.h>
#include <SetupAPI.h>
#include <vector>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <string>
#include <cstring>
#include <sstream>
#include <filesystem>
#include <optional>

#pragma comment(lib, "setupapi.lib")

constexpr uint64_t MFT_REF_MASK = 0x0000'FFFF'FFFF'FFFFULL;
constexpr uint64_t ROOT_RECORD = 5;
constexpr uint16_t   USA_STRIDE = 512;     // NTFS fixups are always per 512 bytes, even on 4K-sector disks
constexpr uint8_t   FN_NAME_OFFSET = 0x42; // name starts at 0x42 inside the $FILE_NAME value


static uint32_t sectorSize = 512;

static const unsigned char basicDataPartitionGUID[16] = {
	0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
	0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

#pragma pack (push, 1)
struct FileRecordHeader {
	uint32_t    magic;              // "FILE"
	uint16_t    updateSequenceOffset;
	uint16_t    updateSequenceSize;
	uint64_t    logSequence;
	uint16_t    sequenceNumber;
	uint16_t    hardLinkCount;
	uint16_t    firstAttributeOffset;       // Number of bytes between the start of the header and the first attribute header.
	uint16_t    flags;              // 0001 = in use, 0010 = directory
	uint32_t    usedSize;
	uint32_t    allocatedSize;
	uint64_t    fileReference;
	uint16_t    nextAttributeID;
	uint16_t    unused;
	uint32_t    recordNumber;           // The record number. We'll need this later.

	bool inUse() const { return (flags & 0x0001) != 0; }
	bool isDirectory() const { return (flags & 0x0002) != 0; }
};

struct AttributeHeader {
	uint32_t    attributeType;
	uint32_t    length;
	uint8_t     nonResident;
	uint8_t     nameLength;
	uint16_t    nameOffset;
	uint16_t    flags;
	uint16_t    attributeID;
};

struct NonResidentAttributeHeader : AttributeHeader
{
	uint64_t firstCluster;
	uint64_t lastCluster;
	uint16_t dataRunsOffset;
	uint16_t compressionUnit;
	uint32_t unused;
	uint64_t attributeAllocated;
	uint64_t attributeSize;
	uint64_t streamDataSize;
};

struct ResidentAttributeHeader : AttributeHeader {
	uint32_t    attributeLength;
	uint16_t    attributeOffset;
	uint8_t     indexed;
	uint8_t     unused;
};

struct FileNameAttributeHeader : ResidentAttributeHeader {
	uint64_t    parentRecordNumber;
	uint64_t    creationTime;
	uint64_t    modificationTime;
	uint64_t    metadataModificationTime;
	uint64_t    readTime;
	uint64_t    allocatedSize;
	uint64_t    realSize;
	uint32_t    flags;
	uint32_t    repase;
	uint8_t     fileNameLength;         // The length of the filename in wide chars.
	uint8_t     namespaceType;          // If this = 2 then it's the DOS name of the file. We ignore these.
	wchar_t     fileName[1];            // The filename in UTF-16.
};
#pragma pack (pop)

static_assert(sizeof(FileRecordHeader) == 0x30, "FileRecordHeader must be 0x30 bytes");
static_assert(offsetof(FileRecordHeader, recordNumber) == 0x2C, "recordNumber must sit at 0x2C");
static_assert(sizeof(ResidentAttributeHeader) == 0x18, "ResidentAttributeHeader must be 0x18 bytes");
static_assert(sizeof(wchar_t) == 2, "names are copied as raw UTF-16; needs 16-bit wchar_t (Windows)");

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
	FILETIME creationTime;
	FILETIME modificationTime;
	FILETIME accessTime;
	bool inUse = false;
	bool isDirectory = false;
	std::vector<FileNameEntry> names;
};

using FileMap = std::unordered_map<uint64_t, File>;

struct ResolvedPath
{
	std::wstring path;          // "\dir\file", or "<?1234>\dir\file" when unresolved
	bool complete = false;      // reached the root (record 5)
	bool viaDeletedDir = false; // passes through a deleted (but not reused) directory
	std::string reason;         // why resolution stopped, if !complete
};

static_assert(sizeof(NonResidentAttributeHeader) == 64, "NonResidentAttributeHeader must be 64 bytes..");
static_assert(offsetof(NonResidentAttributeHeader, dataRunsOffset) == 0x20, "dataRunsOffset must be sitting at 0x20..");


static inline bool has_flag(std::uint32_t value, unsigned int bit)
{
	if (bit >= 32) return false;
	return (value & (std::uint32_t{ 1 } << bit)) != 0;
}

static inline bool inBounds(size_t offset, size_t len, size_t boundary)
{
	return len <= boundary && offset <= boundary - len;
}

std::optional<std::filesystem::path> getPath()
{
	char buff[MAX_PATH] = {};
	std::filesystem::path path;
	OPENFILENAMEA OPFA = {
		.lStructSize = sizeof(OPENFILENAMEA),
		.hwndOwner = NULL,
		.lpstrFilter = "Text Files (*.txt)\0*.txt\0\0",
		.lpstrFile = buff,
		.nMaxFile = MAX_PATH,
		.Flags = OFN_CREATEPROMPT | OFN_OVERWRITEPROMPT,
		.lpstrDefExt = "txt" };

	if (GetSaveFileNameA(&OPFA))
		path = buff;

	else
	{
		std::cout << "Couldn't retrieve path with error code: " << std::hex << CommDlgExtendedError() << std::endl;
		return std::nullopt;
	}

	return path;
}

static bool USAfixup(BYTE* pRec, uint32_t recordSize)
{
	uint32_t usedSize = 0; // used size of the record
	uint16_t firstAttrOff = 0;
	std::memcpy(&usedSize, pRec + 0x18, 4);
	std::memcpy(&firstAttrOff, pRec + 0x14, 2);

	if (firstAttrOff < 0x30 || firstAttrOff % 8 != 0 || !inBounds(firstAttrOff, 16, usedSize))
	{
		std::cout << "Offset is either out of bounds, lower than the minimal amount or misaligned. \n";
		return false;
	}

	if (usedSize > recordSize || usedSize < firstAttrOff)
	{
		std::cout << "Used size is corrupted. Quitting.\n";
		return false;
	}

	// Torn-write check and USA fixup (we check the USA for USN and compare x USNs
	// from sec1 and sec2 ... secX, if they mismatch the record is corrupted, rip

	// if they match, we then replace the last 2 stamp bytes with 
	// original bytes from USA[1] and USA[2] ... USA[X] accordingly
	// this procedure is applied every MFT record


	uint16_t USAoffset = 0;
	uint16_t USAsize = 0;
	std::memcpy(&USAoffset, pRec + 0x04, 2);
	std::memcpy(&USAsize, pRec + 0x06, 2);

	if (!USAoffset || !USAsize)
	{
		std::cout << "USA Offset or USA Size is 0, $MFT.. Quitting";
		return false;
	}

	if (!inBounds(USAoffset, USAsize * 2, usedSize))
	{
		std::cout << "USA exceeds usedSize, corrupted record, quitting.";
		return false;
	}

	// The fixup stride is always 512 bytes, NOT the disk's sector size (on a 4Kn disk bps = 4096,
	// but a 1024-byte record still has 2 strides -> USAsize 3)
	if (recordSize % USA_STRIDE != 0)
		return false;

	const size_t sectorsInFRS = recordSize / USA_STRIDE;

	if (USAsize != sectorsInFRS + 1)
	{
		// USA is made up of 1 stamp number and 1 entry from x sectors
		// so USA size = x + 1
		// thus we check for how many sectors are in file record segment and add 1 to it
		std::cout << "USA size mismatch that of FRS size read from NTFS boot sector, record is corrupted";
		return false;
	}

	auto* temp = pRec + USAoffset;
	auto* USA = reinterpret_cast<WORD*>(temp);

	for (size_t i = USA_STRIDE; i <= recordSize; i += USA_STRIDE)
	{
		// if they dont match at any point, quit
		if (std::memcmp(&pRec[i - 2], USA, 2))
		{
			std::cout << "USN don't match, torn-write detected, quitting..";
			return false;
		}
	}

	for (size_t i = USA_STRIDE, j = 1; i <= recordSize && j <= sectorsInFRS; i += USA_STRIDE, j++)
	{
		std::memcpy(&pRec[i - 2], &USA[j], 2);
	}

	return true;
}

// Reads one resident $FILE_NAME attribute. 'attr' points at the attribute header.
// Uses the value offset stored in the header instead of assuming the value starts at 0x18.
static bool ParseFileName(const BYTE* attr, FileNameEntry& out)
{
	const auto* rh = reinterpret_cast<const ResidentAttributeHeader*>(attr);
	const size_t valueOff = rh->attributeOffset;
	const size_t valueLen = rh->attributeLength;

	if (!inBounds(valueOff, valueLen, rh->length) || valueLen < FN_NAME_OFFSET)
		return false;

	const BYTE* value = attr + valueOff;
	const uint8_t nameLen = value[0x40];  // in UTF-16 units
	const uint8_t nameSpace = value[0x41];

	if (nameSpace == 2)                   // DOS names are skipped
		return false;
	if (!inBounds(FN_NAME_OFFSET, static_cast<size_t>(nameLen) * 2, valueLen))
		return false;

	std::memcpy(&out.parentRef, value, 8);
	out.nameSpace = nameSpace;
	out.name.resize(nameLen);
	std::memcpy(out.name.data(), value + FN_NAME_OFFSET, static_cast<size_t>(nameLen) * 2);
	return true;
}

// Prefer the Win32 (1) or Win32+DOS (3) name; fall back to POSIX
static const FileNameEntry& PreferredName(const File& f)
{
	for (const auto& n : f.names)
		if (n.nameSpace == 1 || n.nameSpace == 3)
			return n;
	return f.names.front();
}

// Walks parent references up to the root, checking the sequence number at every step.
static ResolvedPath ResolvePath(const FileMap& records, const FileNameEntry& start)
{
	ResolvedPath out;
	std::vector<const std::wstring*> parts{ &start.name };
	std::unordered_set<uint64_t> visited;
	uint64_t ref = start.parentRef;

	while (true)
	{
		const uint64_t recNo = ref & MFT_REF_MASK;
		const uint16_t seq = static_cast<uint16_t>(ref >> 48);

		if (recNo == ROOT_RECORD) { out.complete = true; break; }

		if (!visited.insert(recNo).second)
		{
			out.reason = "cycle at record " + std::to_string(recNo);
			break;
		}

		auto it = records.find(recNo);
		if (it == records.end())
		{
			out.reason = "parent record " + std::to_string(recNo) + " not found";
			break;
		}
		const File& parent = it->second;

		if (!parent.isDirectory)
		{
			out.reason = "parent slot " + std::to_string(recNo) + " now holds a file";
			break;
		}

		if (parent.sequenceNumber != seq)
		{
			// Windows bumps the sequence number when a record is freed, so a deleted
			// directory that was NOT reused shows seq + 1. Anything else = slot reused.
			const bool deletedNotReused =
				!parent.inUse && parent.sequenceNumber == static_cast<uint16_t>(seq + 1);
			if (!deletedNotReused)
			{
				out.reason = "parent slot " + std::to_string(recNo) + " was reused (seq " +
					std::to_string(seq) + " vs " + std::to_string(parent.sequenceNumber) + ")";
				break;
			}
			out.viaDeletedDir = true;
		}
		else if (!parent.inUse)
			out.viaDeletedDir = true;

		const FileNameEntry& pn = PreferredName(parent);
		parts.push_back(&pn.name);
		ref = pn.parentRef;
	}

	// Unresolved: keep the part we could rebuild, prefixed with the dead-end record number
	if (!out.complete)
		out.path = L"<?" + std::to_wstring(ref & MFT_REF_MASK) + L">";
	for (auto it = parts.rbegin(); it != parts.rend(); ++it)
	{
		out.path += L'\\';
		out.path += **it;
	}
	return out;
}

static std::string ToUtf8(const std::wstring& text)
{
	if (text.empty()) return {};
	int len = static_cast<int>(text.size());
	int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), len, NULL, 0, NULL, NULL);
	if (size <= 0) return {};
	std::string result(size, '\0');
	if (WideCharToMultiByte(CP_UTF8, 0, text.data(), len, result.data(), size, NULL, NULL) != size)
		return {};

	return result;
}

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
	std::vector<BYTE> sector(sectorSize);
	auto* buffer = sector.data();
	BOOL readSuccess = ReadFile(driveHandle, buffer, sectorSize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != sectorSize)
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

	readSuccess = ReadFile(driveHandle, buffer, sectorSize, &bytesRead, NULL);

	if (!readSuccess || bytesRead != sectorSize)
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
	largeInt.QuadPart = firstLBAinSectors * sectorSize; // File pointer points to first entry
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << GetLastError() << std::endl;
		CloseHandle(driveHandle);
		return -1;
	}
	readSuccess = ReadFile(driveHandle, buffer, sectorSize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != sectorSize)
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
	uint64_t totalSectors = 0;
	std::memcpy(&totalSectors, buffer + 0x28, 8);
	std::memcpy(&bps, buffer + 0x0B, 2);
	spc = buffer[0x0D] <= 0x80 ? buffer[0x0D] : std::uint32_t{ 1 } << (256 - buffer[0x0D]);
	std::memcpy(&MFTcn, buffer + 0x30, 8);
	if (buffer[0x40] >= 0x80) // if it can be interpreted as negative then the value is in bytes
	{
		frsSize = 1u << (256 - buffer[0x40]);
	}
	else // the value is in clusters
	{
		frsSize = buffer[0x40] * spc * bps;
	}

	sectorSize = bps;

	if (bps < 512 || spc == 0 || MFTcn == 0 || frsSize % sectorSize != 0)
	{
		std::cout << "BPS, SPC or MFTCn is incorrect.\n";
		CloseHandle(driveHandle);
		return -1;
	}
	uint64_t totalClusters = totalSectors / spc;
	std::cout << "----------\n" << std::dec
		<< "BpS (0x0B): " << bps
		<< "\nTotal Clusters in the Volume (0x28): " << totalClusters
		<< "\nSpC (0x0D): " << spc
		<< "\nMaster File Table Cluster Number (0x30): " << MFTcn
		<< "\nBytes Per File Record Segment (0x40): " << frsSize
		<< std::endl;

	uint64_t partitionOffset = firstLBAinSectors * sectorSize;
	uint64_t mftOffset = partitionOffset + MFTcn * bps * spc;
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

	uint32_t usedSize = 0; // used size of the record
	uint16_t firstAttrOff = 0;
	std::memcpy(&usedSize, pmftrec + 0x18, 4);
	std::memcpy(&firstAttrOff, pmftrec + 0x14, 2);

	// Same validation + torn-write check + fixup as every other record
	if (!USAfixup(pmftrec, frsSize))
	{
		std::cout << "$MFT record 0 failed USA fixup. Quitting.\n";
		CloseHandle(driveHandle);
		return -1;
	}

	BYTE* attr = pmftrec + firstAttrOff;

	std::uint32_t typeCode = 0;
	std::uint32_t attrLength = 0;
	uint64_t pos = firstAttrOff;
	NonResidentAttributeHeader dataAttr = {};
	bool dataFound = false;

	while (true)
	{
		if (!inBounds(pos, 4, usedSize)) {
			std::cout << "Corrupted record..\n";
			CloseHandle(driveHandle);
			return -1;
		}

		std::memcpy(&typeCode, attr, 4);

		if (typeCode == 0xFFFFFFFF)
		{
			std::cout << "Attribute list end..\n";
			break;
		}

		if (!inBounds(pos, 8, usedSize)) {
			std::cout << "Corrupted record..\n";
			CloseHandle(driveHandle);
			return -1;
		}

		std::memcpy(&attrLength, attr + 0x04, 4);
		if (attrLength < 16 || attrLength % 8 != 0 || !inBounds(pos, attrLength, usedSize))
		{
			std::cout << "Attribute length is either not 16 bytes(at least), not divisible by 8 or out of bounds! Quitting.";
			CloseHandle(driveHandle);
			return -1;
		}

		std::uint8_t nameLen = 1;
		std::uint8_t nonresFlag = 0;
		std::memcpy(&nameLen, attr + 0x09, 1);
		std::memcpy(&nonresFlag, attr + 0x08, 1);
		if (typeCode == 0x80 && nameLen == 0 && nonresFlag != 0)
		{
			if (attrLength >= sizeof(NonResidentAttributeHeader))
			{
				std::memcpy(&dataAttr, attr, sizeof(NonResidentAttributeHeader));
				dataFound = true;
			}
			else
			{
				std::cout << "Attribute length mismatch with the documented NonResidentAttributeHeader size.."
					<< "Quitting.";
				CloseHandle(driveHandle);
				return -1;
			}
			break;
		}
		else
			attr = attr + attrLength;
		pos += attrLength;
	}

	if (!dataFound)
	{
		std::cout << "Non-resident $DATA attribute could not be found! Quitting.";
		CloseHandle(driveHandle);
		return -1;
	}

	uint8_t dataRunHeader = 0;
	uint64_t clusterNumber = 0;
	uint16_t dataRunsOffsetIndex = dataAttr.dataRunsOffset;
	uint64_t rawPos = 0;
	uint64_t bpc = bps * spc;
	uint64_t vcn = dataAttr.firstCluster;
	uint64_t runStartVcn = 0;

	const size_t MFT_FILES_PER_BUFFER = 16384;
	std::vector<uint8_t>fileBuffer(frsSize * MFT_FILES_PER_BUFFER);

	// Deleted records + every directory (live ones are needed as parents), keyed by record number
	FileMap records;

	while (true)
	{

		if (dataRunsOffsetIndex >= attrLength)
		{
			std::cout << "Corrupt record, attribute length is: " << attrLength << " you can't read beyond" << std::endl;
			CloseHandle(driveHandle);
			return -1;
		}

		dataRunHeader = attr[dataRunsOffsetIndex]; // read the next data run header

		if (dataRunHeader == 0x00)
			break;

		if (vcn > dataAttr.lastCluster + 1)
		{
			std::cout << "Corrupted record, VCN can't be bigger than stated on the $DATA attr";
			CloseHandle(driveHandle);
			return -1;
		}

		uint8_t offsetFieldBytes = dataRunHeader >> 4; // high nibble for offset bytes
		uint8_t lengthFieldBytes = dataRunHeader & 0x0F; // low nibble for length bytes

		if (lengthFieldBytes == 0 || lengthFieldBytes > 8 || offsetFieldBytes > 8)
		{
			std::cout << "Corrupted record, cluster cap is 8 bytes max.";
			CloseHandle(driveHandle);
			return -1;
		}

		if (offsetFieldBytes + lengthFieldBytes > attrLength - dataRunsOffsetIndex - 1)
		{
			std::cout << "Corrupted record, field bytes exceed over attribute boundaries..";
			CloseHandle(driveHandle);
			return -1;
		}

		uint64_t drLengthinClusters = 0;
		uint64_t drOffset = 0;

		for (size_t i = 0; i < lengthFieldBytes; i++)
		{
			drLengthinClusters |= static_cast<uint64_t>(attr[dataRunsOffsetIndex + 1 + i]) << (i * 8);
		}

		if (drLengthinClusters == 0 || drLengthinClusters > totalClusters)
		{
			std::cout << "Invalid data run cluster length..";
			CloseHandle(driveHandle);
			return -1;
		}

		for (size_t i = 0; i < offsetFieldBytes; i++)
		{
			drOffset |= static_cast<uint64_t>(attr[dataRunsOffsetIndex + lengthFieldBytes + 1 + i]) << (i * 8);
		}

		runStartVcn = vcn;
		vcn += drLengthinClusters;

		dataRunsOffsetIndex += 1 + lengthFieldBytes + offsetFieldBytes;
		// advance in data runs, 1 for the header itself

		if (offsetFieldBytes == 0) // if its a sparse run
			continue;
		else
		{
			if ((drOffset >> (8 * offsetFieldBytes - 1)) & std::uint64_t{ 1 }) // sign extend if top bit is 1
			{
				for (size_t i = offsetFieldBytes; i < 8; i++)
					drOffset |= static_cast<uint64_t>(0xFF) << i * 8;
			}
			clusterNumber += drOffset;

			if (clusterNumber >= totalClusters)
			{
				std::cout << "Underflow occurred, cluster number can't be greater than total clusters..\n";
				CloseHandle(driveHandle);
				return -1;
			}



			rawPos = partitionOffset + clusterNumber * bpc;
		}


		size_t filesRemaining = (drLengthinClusters * bpc) / frsSize;
		size_t filesToLoad = MFT_FILES_PER_BUFFER;

		// MFT index of the first record in this run: runs are in VCN order,
		// so VCN * bytes-per-cluster / record-size is the logical record number
		uint64_t nextRecordIndex = runStartVcn * bpc / frsSize;
		largeInt.QuadPart = rawPos; // position in the disk where the runlist starts
		// relative to last LCN

		if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
		{
			std::cout << "SetFilePointerEx failed with error code: " << GetLastError() << std::endl;
			CloseHandle(driveHandle);
			return -1;
		}


		while (filesRemaining)
		{
			if (filesRemaining < filesToLoad) filesToLoad = filesRemaining;
			readSuccess = ReadFile(driveHandle, fileBuffer.data(),
				filesToLoad * frsSize, &bytesRead, NULL);
			if (!readSuccess || bytesRead != filesToLoad * frsSize)
			{
				std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
				CloseHandle(driveHandle);
				return -1;
			}

			filesRemaining -= filesToLoad;

			for (size_t i = 0; i < filesToLoad; i++, nextRecordIndex++)
			{
				BYTE* recBytes = fileBuffer.data() + i * frsSize;
				auto* pRec = reinterpret_cast<FileRecordHeader*>(recBytes);

				if (pRec->magic != 0x454C4946) // "FILE"
					continue;
				if (!USAfixup(recBytes, frsSize))
					continue;

				// keep deleted records and every directory, skip live regular files
				if (pRec->inUse() && !pRec->isDirectory())
					continue;

				// extension records (base reference != 0): their $FILE_NAME lives in the base record
				if (pRec->fileReference != 0)
					continue;

				// 0x2C only exists in NTFS 3.1+. There the USA starts right after the header (0x30);
				// in 3.0 it starts at 0x2A and overlaps this field, so only compare when its present
				if (pRec->updateSequenceOffset >= sizeof(FileRecordHeader) &&
					pRec->recordNumber != static_cast<uint32_t>(nextRecordIndex))
				{
					std::cout << "Record number mismatch at MFT index " << std::dec << nextRecordIndex
						<< " (header says " << pRec->recordNumber << "), skipping.\n";
					continue;
				}

				File file{};
				file.recordNumber = nextRecordIndex;
				file.sequenceNumber = pRec->sequenceNumber;
				file.inUse = pRec->inUse();
				file.isDirectory = pRec->isDirectory();

				size_t attrPos = pRec->firstAttributeOffset;
				while (inBounds(attrPos, 4, pRec->usedSize))
				{
					BYTE* attrBytes = recBytes + attrPos;
					auto* attrheader = reinterpret_cast<AttributeHeader*>(attrBytes);

					if (attrheader->attributeType == 0xFFFFFFFF)
						break;

					if (!inBounds(attrPos, sizeof(AttributeHeader), pRec->usedSize) ||
						attrheader->length < 16 || attrheader->length % 8 != 0 ||
						!inBounds(attrPos, attrheader->length, pRec->usedSize))
						break; // corrupt attribute chain, keep whatever names we already have

					// a record can hold several $FILE_NAMEs (hard links), collect them all
					if (attrheader->attributeType == 0x30 && !attrheader->nonResident &&
						attrheader->length >= sizeof(ResidentAttributeHeader))
					{
						FileNameEntry entry{};
						if (ParseFileName(attrBytes, entry))
							file.names.push_back(std::move(entry));
					}

					attrPos += attrheader->length;
				}

				if (!file.names.empty())
					records[file.recordNumber] = std::move(file);
			}
		}


	}

	if (vcn == dataAttr.lastCluster + 1)
	{
		std::cout << "The runlist covers all files..\n";
	}
	else if (vcn <= dataAttr.lastCluster)
	{
		std::cout << "Rest of the runs live in $ATTRIBUTE_LIST\n";
	}

	
	std::vector<const File*> deleted;
	for (const auto& [recNo, f] : records)
		if (!f.inUse)
			deleted.push_back(&f);
	std::sort(deleted.begin(), deleted.end(),
		[](const File* a, const File* b) { return a->recordNumber < b->recordNumber; });

	size_t resolvedCount = 0, unresolvedCount = 0;
	std::ostringstream oss;
	for (const File* f : deleted)
	{
		for (const auto& name : f->names) // one line per hard link
		{
			ResolvedPath p = ResolvePath(records, name);
			(p.complete ? resolvedCount : unresolvedCount)++;

			oss << "[" << f->recordNumber << "] "
				<< (f->isDirectory ? "<DIR> " : "")
				<< ToUtf8(p.path);
			if (p.viaDeletedDir) oss << "  (via deleted folder)";
			if (!p.complete)     oss << "  [unresolved: " << p.reason << "]";
			oss << "\n";
		}
	}

	std::string ssbuff = oss.str();
	std::cout << "Finished sorting, traversing deleted records and paths were created" <<
		"Now, select where you want to store the information at.\n";

	Sleep(2000);

	if (auto path = getPath())
	{
		HANDLE hFile = CreateFileW
		(
			path.value().c_str(),
			GENERIC_READ | GENERIC_WRITE,
			0,
			NULL,
			OPEN_ALWAYS,
			FILE_ATTRIBUTE_NORMAL,
			NULL
		);

		if (hFile != INVALID_HANDLE_VALUE)
		{
			bool existed = (GetLastError() == ERROR_ALREADY_EXISTS);

			DWORD bytesWritten = 0;
			DWORD fPointer = SetFilePointer(
				hFile,
				0,
				NULL,
				FILE_END
			);

			if (fPointer == INVALID_SET_FILE_POINTER)
				std::cout << "An error has occurred setting the file pointer: " << GetLastError() << std::endl;
			else
			{
				BOOL wFile = false;
				if (!existed)
				{
					wFile = WriteFile(hFile, "\xEF\xBB\xBF", 3, &bytesWritten, NULL);
					if (!wFile) std::cout << "Write to text file failed with error code:" << GetLastError() << std::endl;
				}
				// if file exists, no need to append BOM (so we're overwriting to the already existing)
				wFile = WriteFile(hFile, ssbuff.data(), ssbuff.size(), &bytesWritten, NULL);
				if (!wFile) std::cout << "Write to text file failed with error code:" << GetLastError() << std::endl;
			}
			CloseHandle(hFile);
		}
		else
			std::cout << "Failed to create a text file..\n";

	}

	std::cout << "\nRecords kept: " << records.size()
		<< "  Deleted entries: " << deleted.size()
		<< "  Full paths: " << resolvedCount
		<< "  Unresolved: " << unresolvedCount << std::endl;





	CloseHandle(driveHandle);
}
