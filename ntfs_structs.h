#pragma once

#include <cstdint>
#include <cstddef>

constexpr uint64_t MFT_REF_MASK = 0x0000'FFFF'FFFF'FFFFULL;
constexpr uint64_t ROOT_RECORD = 5;
constexpr uint16_t   USA_STRIDE = 512;     // NTFS fixups are always per 512 bytes, even on 4K-sector disks
constexpr uint8_t   FN_NAME_OFFSET = 0x42; // name starts at 0x42 inside the $FILE_NAME value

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


static_assert(sizeof(FileRecordHeader) == 0x30, "FileRecordHeader must be 0x30 bytes");
static_assert(offsetof(FileRecordHeader, recordNumber) == 0x2C, "recordNumber must sit at 0x2C");
static_assert(sizeof(ResidentAttributeHeader) == 0x18, "ResidentAttributeHeader must be 0x18 bytes");
static_assert(sizeof(wchar_t) == 2, "names are copied as raw UTF-16; needs 16-bit wchar_t (Windows)");

static_assert(sizeof(NonResidentAttributeHeader) == 64, "NonResidentAttributeHeader must be 64 bytes..");
static_assert(offsetof(NonResidentAttributeHeader, dataRunsOffset) == 0x20, "dataRunsOffset must be sitting at 0x20..");
