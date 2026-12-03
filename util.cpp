#include "util.h"

#include <Windows.h>

std::string ToUtf8(const std::wstring& text)
{
	if (text.empty()) return {};
	int len = static_cast<int>(text.size());
	int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), len, NULL, 0, NULL, NULL);
	if (size <= 0) return {};
	std::string result(size, '\0');
	if (WideCharToMultiByte(CP_UTF8, 0, text.data(), len, result.data(), size, NULL, NULL) != size)
		return {};

	return result;
}

std::string TrimSpaces(std::string s)
{
	const auto first = s.find_first_not_of(' ');
	if (first == std::string::npos)
		return {};
	const auto last = s.find_last_not_of(' ');
	return s.substr(first, last - first + 1);
}
