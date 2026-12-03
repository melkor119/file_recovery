#pragma once

#include <string>

#include "ntfs.h"

struct ResolvedPath
{
	std::wstring path;          // "\dir\file", or "<?1234>\dir\file" when unresolved
	bool complete = false;      // reached the root (record 5)
	bool viaDeletedDir = false; // passes through a deleted (but not reused) directory
	std::string reason;         // why resolution stopped, if !complete
};

const FileNameEntry& PreferredName(const File& f);
ResolvedPath ResolvePath(const FileMap& records, const FileNameEntry& start);
