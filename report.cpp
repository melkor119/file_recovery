#include "report.h"

#include <Windows.h>
#include <iostream>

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
		.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT,
		.lpstrDefExt = "txt" };

	if (GetSaveFileNameA(&OPFA))
		path = buff;

	else
	{
		DWORD err = CommDlgExtendedError();
		if (err == 0)
			std::cout << "Save cancelled.\n";
		else
			std::cout << "Couldn't retrieve path with error code: " << std::hex << err << std::dec << std::endl;
		return std::nullopt;
	}

	return path;
}

bool WriteReport(const std::filesystem::path& path, const std::string& content)
{
	HANDLE hFile = CreateFileW
	(
		path.c_str(),
		GENERIC_WRITE,
		0,
		NULL,
		CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL,
		NULL
	);

	if (hFile == INVALID_HANDLE_VALUE)
	{
		std::cout << "Failed to create a text file..\n";
		return false;
	}

	bool ok = true;
	DWORD bytesWritten = 0;
	BOOL wFile = WriteFile(hFile, "\xEF\xBB\xBF", 3, &bytesWritten, NULL);
	if (!wFile || bytesWritten != 3)
	{
		std::cout << "Write to text file failed with error code:" << GetLastError() << std::endl;
		ok = false;
	}
	else
	{
		wFile = WriteFile(hFile, content.data(), static_cast<DWORD>(content.size()), &bytesWritten, NULL);
		if (!wFile || bytesWritten != content.size())
		{
			std::cout << "Write to text file failed with error code:" << GetLastError() << std::endl;
			ok = false;
		}
	}
	CloseHandle(hFile);
	return ok;
}
