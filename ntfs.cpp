#include "ntfs.h"
#include "paths.h"
#include "util.h"

#include <algorithm>
#include <cstring>
#include <iostream>

bool USAfixup(BYTE* pRec, uint32_t recordSize)
{
	uint32_t usedSize = 0; // used size of the record
	uint16_t firstAttrOff = 0;
	std::memcpy(&usedSize, pRec + 0x18, 4);
	std::memcpy(&firstAttrOff, pRec + 0x14, 2);

	if (firstAttrOff < 0x30 || firstAttrOff % 8 != 0 || !inBounds(firstAttrOff, 16, usedSize))
	{
		// Offset is either out of bounds, lower than the minimal amount or misaligned.
		return false;
	}

	if (usedSize > recordSize || usedSize < firstAttrOff)
	{
		// Used size is corrupted.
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
		std::cout << "USA Offset or USA Size is 0, $MFT.. Quitting\n";
		return false;
	}

	if (!inBounds(USAoffset, USAsize * 2, usedSize))
	{
		std::cout << "USA exceeds usedSize, corrupted record, quitting.\n";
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
		std::cout << "USA size mismatch that of FRS size read from NTFS boot sector, record is corrupted\n";
		return false;
	}

	auto* temp = pRec + USAoffset;
	auto* USA = reinterpret_cast<WORD*>(temp);

	for (size_t i = USA_STRIDE; i <= recordSize; i += USA_STRIDE)
	{
		// if they dont match at any point, quit
		if (std::memcmp(&pRec[i - 2], USA, 2))
		{
			std::cout << "USN don't match, torn-write detected, quitting..\n";
			return false;
		}
	}

	for (size_t i = USA_STRIDE, j = 1; i <= recordSize && j <= sectorsInFRS; i += USA_STRIDE, j++)
	{
		std::memcpy(&pRec[i - 2], &USA[j], 2);
	}

	return true;
}

// Reads one resident $FILE_NAME attribute, 'attr' points at the attribute header
// Uses the value offset stored in the header instead of assuming the value starts at 0x18
bool ParseFileName(const BYTE* attr, FileNameEntry& out)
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

bool ScanVolume(HANDLE driveHandle, uint64_t partitionOffset, uint32_t diskSectorSize,
	const std::wstring& drivePrefix, std::ostringstream& oss, ScanStats& total)
{
	DWORD bytesRead = 0;
	std::vector<BYTE> sector(diskSectorSize);
	auto* buffer = sector.data();

	LARGE_INTEGER largeInt;
	largeInt.QuadPart = partitionOffset;
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << std::dec << GetLastError() << std::endl;
		return false;
	}
	BOOL readSuccess = ReadFile(driveHandle, buffer, diskSectorSize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != diskSectorSize)
	{
		std::cout << "ReadFile failed! Error " << std::dec << GetLastError() << std::endl;
		return false;
	}


	if (!std::memcmp(buffer + 0x3, "NTFS    ", 8))
		std::cout << "This is an NTFS boot sector.\n";
	else
	{
		std::cout << "Not an NTFS file system!\n";
		return false;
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

	if (bps < 512 || spc == 0 || MFTcn == 0 || frsSize % bps != 0)
	{
		std::cout << "BPS, SPC or MFTCn is incorrect.\n";
		return false;
	}
	uint64_t totalClusters = totalSectors / spc;
	std::cout << "----------\n" << std::dec
		<< "BpS (0x0B): " << bps
		<< "\nTotal Clusters in the Volume (0x28): " << totalClusters
		<< "\nSpC (0x0D): " << spc
		<< "\nMaster File Table Cluster Number (0x30): " << MFTcn
		<< "\nBytes Per File Record Segment (0x40): " << frsSize
		<< std::endl;

	uint64_t mftOffset = partitionOffset + MFTcn * bps * spc;
	if (mftOffset % 512 != 0)
	{
		std::cout << "Master File Table address must be a multiple of 512!\n";
		return false;
	}

	largeInt.QuadPart = mftOffset;  // File pointer points to Master File Table
	if (!SetFilePointerEx(driveHandle, largeInt, NULL, FILE_BEGIN))
	{
		std::cout << "SetFilePointerEx failed with error code: " << GetLastError() << std::endl;
		return false;
	}
	std::vector<BYTE> mftrec(frsSize);
	auto* pmftrec = mftrec.data();
	readSuccess = ReadFile(driveHandle, pmftrec, frsSize, &bytesRead, NULL);
	if (!readSuccess || bytesRead != frsSize)
	{
		std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
		return false;
	}

	if (std::memcmp(pmftrec, "FILE", 4))
	{
		if (!std::memcmp(pmftrec, "BAAD", 4))
		{
			std::cout << "Check disk (chkdsk) ran. Quitting\n";
			return false;
		}
		else
		{
			std::cout << "Unknown MFT record signature encounter.\n";
			return false;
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
		return false;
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
			return false;
		}

		std::memcpy(&typeCode, attr, 4);

		if (typeCode == 0xFFFFFFFF)
		{
			std::cout << "Attribute list end..\n";
			break;
		}

		if (!inBounds(pos, 8, usedSize)) {
			std::cout << "Corrupted record..\n";
			return false;
		}

		std::memcpy(&attrLength, attr + 0x04, 4);
		if (attrLength < 16 || attrLength % 8 != 0 || !inBounds(pos, attrLength, usedSize))
		{
			std::cout << "Attribute length is either not 16 bytes(at least), not divisible by 8 or out of bounds! Quitting.\n";
			return false;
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
					<< "Quitting.\n";
				return false;
			}
			break;
		}
		else
			attr = attr + attrLength;
		pos += attrLength;
	}

	if (!dataFound)
	{
		std::cout << "Non-resident $DATA attribute could not be found! Quitting.\n";
		return false;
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
			return false;
		}

		dataRunHeader = attr[dataRunsOffsetIndex]; // read the next data run header

		if (dataRunHeader == 0x00)
			break;

		if (vcn > dataAttr.lastCluster + 1)
		{
			std::cout << "Corrupted record, VCN can't be bigger than stated on the $DATA attr\n";
			return false;
		}

		uint8_t offsetFieldBytes = dataRunHeader >> 4; // high nibble for offset bytes
		uint8_t lengthFieldBytes = dataRunHeader & 0x0F; // low nibble for length bytes

		if (lengthFieldBytes == 0 || lengthFieldBytes > 8 || offsetFieldBytes > 8)
		{
			std::cout << "Corrupted record, cluster cap is 8 bytes max.\n";
			return false;
		}

		if (offsetFieldBytes + lengthFieldBytes > attrLength - dataRunsOffsetIndex - 1)
		{
			std::cout << "Corrupted record, field bytes exceed over attribute boundaries..\n";
			return false;
		}

		uint64_t drLengthinClusters = 0;
		uint64_t drOffset = 0;

		for (size_t i = 0; i < lengthFieldBytes; i++)
		{
			drLengthinClusters |= static_cast<uint64_t>(attr[dataRunsOffsetIndex + 1 + i]) << (i * 8);
		}

		if (drLengthinClusters == 0 || drLengthinClusters > totalClusters)
		{
			std::cout << "Invalid data run cluster length..\n";
			return false;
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
				return false;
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
			return false;
		}


		while (filesRemaining)
		{
			if (filesRemaining < filesToLoad) filesToLoad = filesRemaining;
			readSuccess = ReadFile(driveHandle, fileBuffer.data(),
				filesToLoad * frsSize, &bytesRead, NULL);
			if (!readSuccess || bytesRead != filesToLoad * frsSize)
			{
				std::cout << "ReadFile failed! Error " << GetLastError() << std::endl;
				return false;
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
		std::cout << "The runlist covers this particular non-resident attribute extent.\n"
				  << "ATTRIBUTE_LIST needs to be checked for other possible extents... \n";
	}
	


	std::vector<const File*> deleted;
	for (const auto& [recNo, f] : records)
		if (!f.inUse)
			deleted.push_back(&f);
	std::sort(deleted.begin(), deleted.end(),
		[](const File* a, const File* b) { return a->recordNumber < b->recordNumber; });

	size_t resolvedCount = 0, unresolvedCount = 0;
	for (const File* f : deleted)
	{
		for (const auto& name : f->names) // one line per hard link
		{
			ResolvedPath p = ResolvePath(records, name);
			(p.complete ? resolvedCount : unresolvedCount)++;

			oss << "[" << f->recordNumber << "] "
				<< (f->isDirectory ? "<DIR> " : "")
				<< ToUtf8(drivePrefix + p.path);
			if (p.viaDeletedDir) oss << "  (via deleted folder)";
			if (!p.complete)     oss << "  [unresolved: " << p.reason << "]";
			oss << "\n";
		}
	}

	std::cout << std::dec << "Records kept: " << records.size()
		<< "  Deleted entries: " << deleted.size()
		<< "  Full paths: " << resolvedCount
		<< "  Unresolved: " << unresolvedCount << std::endl;

	total.kept += records.size();
	total.deleted += deleted.size();
	total.resolved += resolvedCount;
	total.unresolved += unresolvedCount;

	return true;
}
