#pragma once

#include <filesystem>
#include <optional>
#include <string>

std::optional<std::filesystem::path> getPath();
bool WriteReport(const std::filesystem::path& path, const std::string& content);
