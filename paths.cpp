#include "paths.h"

#include <unordered_set>
#include <vector>

// Prefer the Win32 (1) or Win32+DOS (3) name; fall back to POSIX
const FileNameEntry& PreferredName(const File& f)
{
	for (const auto& n : f.names)
		if (n.nameSpace == 1 || n.nameSpace == 3)
			return n;
	return f.names.front();
}

// Walks parent references up to the root, checking the sequence number at every step
ResolvedPath ResolvePath(const FileMap& records, const FileNameEntry& start)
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
			// directory that was NOT reused shows seq + 1
			// Anything else = slot reused
			const bool deletedNotReused = !parent.inUse && parent.sequenceNumber == static_cast<uint16_t>(seq + 1);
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
