#pragma once

#include <string>
#include <cstddef>

inline bool inBounds(size_t offset, size_t len, size_t boundary)
{
	return len <= boundary && offset <= boundary - len;
}

std::string ToUtf8(const std::wstring& text);
std::string TrimSpaces(std::string s);
