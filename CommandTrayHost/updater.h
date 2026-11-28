#pragma once

#include <string>

BOOL UpdaterChecker(PCWSTR lpUrl, HANDLE &hThread);

// Exposed helpers for updater security and version validation.
bool is_new_version(const std::wstring& tag_name, const std::wstring& current_version = VERSION_NUMS);
bool is_trusted_download_url(const std::wstring& url);
bool is_safe_asset_filename(const std::wstring& filename);
bool compute_file_sha256(const std::wstring& filePath, std::wstring& outHexLower);
bool parse_expected_sha256(const std::string& sumsContent, const std::wstring& assetName, std::wstring& outHexLower);
