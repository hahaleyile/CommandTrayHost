#include "stdafx.h"
#include "updater.h"
#include "utils.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

// Minimal stubs for symbols referenced by updater.cpp's UI/runtime paths.
std::atomic<int> atom_variable_for_updater{ 0 };
bool skip_prerelease = true;
bool keep_update_history = false;
BOOL isZHCN = FALSE;
HWND hWnd = NULL;
TCHAR szPathToExe[MAX_PATH * 10] = L"";
TCHAR szPathToExeDir[MAX_PATH * 10] = L"";

int msg_prompt(_In_opt_ LPCTSTR, _In_opt_ LPCTSTR, _In_ UINT) { return IDNO; }
std::string translate(const std::string& s) { return s; }

std::wstring utf8_to_wstring(const std::string& str)
{
	if (str.empty()) return L"";
	int len = MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), NULL, 0);
	if (len <= 0) return L"";
	std::wstring out(static_cast<size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, str.data(), static_cast<int>(str.size()), &out[0], len);
	return out;
}

static int g_passed = 0;
static int g_failed = 0;

static void check(const char* name, bool cond)
{
	if (cond)
	{
		++g_passed;
		std::printf("[PASS] %s\n", name);
	}
	else
	{
		++g_failed;
		std::printf("[FAIL] %s\n", name);
	}
}

int main()
{
	// 1. Version comparison (SemVer + legacy -b builds + invalid/overflow inputs)
	check("U1 SemVer major/minor/patch newer", is_new_version(L"v2.1.0", L"2.0.0"));
	check("U2 SemVer equal returns false", !is_new_version(L"v2.0.0", L"2.0.0"));
	check("U3 SemVer older returns false", !is_new_version(L"1.9.9", L"2.0.0"));
	check("U4 Legacy -b build newer", is_new_version(L"2.3-b12", L"2.3-b11"));
	check("U5 Legacy -b build equal returns false", !is_new_version(L"2.3-b12", L"2.3-b12"));
	check("U6 Legacy -b build older returns false", !is_new_version(L"2.3-b10", L"2.3-b11"));
	check("U7 SemVer patch newer than legacy -b", is_new_version(L"v2.3.5", L"2.3.4-b99"));
	check("U8 Legacy -b post-release build newer than base", is_new_version(L"2.3.4-b5", L"2.3.4"));
	check("U9 Final release newer than -rc prerelease", is_new_version(L"v2.1.0", L"v2.1.0-rc1"));
	check("U10 Prerelease older than final release", !is_new_version(L"v2.1.0-rc1", L"v2.1.0"));
	check("U11 Invalid/empty/overflow tags fail safely",
		!is_new_version(L"", L"2.0.0") &&
		!is_new_version(L"nightly", L"2.0.0") &&
		!is_new_version(L"99999999999999999999999999.0.0", L"2.0.0"));

	// 2. Trusted download URL allowlist
	check("U12 Allow official GitHub HTTPS URLs",
		is_trusted_download_url(L"https://github.com/rexdf/CommandTrayHost/releases/download/v2.4.0/CommandTrayHost.zip") &&
		is_trusted_download_url(L"https://objects.githubusercontent.com/github-production-release-asset/123") &&
		is_trusted_download_url(L"https://release-assets.githubusercontent.com/github-production-release-asset/456") &&
		is_trusted_download_url(L"https://api.github.com/repos/rexdf/CommandTrayHost/releases"));
	check("U13 Reject HTTP, spoofed hosts, credentials, custom ports",
		!is_trusted_download_url(L"http://github.com/rexdf/CommandTrayHost/releases/download/v2.4.0/a.zip") &&
		!is_trusted_download_url(L"https://github.com.evil.com/a.zip") &&
		!is_trusted_download_url(L"https://evil.com/github.com/a.zip") &&
		!is_trusted_download_url(L"https://user:pass@github.com/a.zip") &&
		!is_trusted_download_url(L"https://github.com:8443/a.zip") &&
		!is_trusted_download_url(L"file:///C:/evil.zip"));

	// 3. Safe asset filename validation
	check("U14 Safe asset filenames accepted",
		is_safe_asset_filename(L"CommandTrayHost-v2.4.0.zip") &&
		is_safe_asset_filename(L"SHA256SUMS.txt"));
	check("U15 Path traversal and illegal filenames rejected",
		!is_safe_asset_filename(L"") &&
		!is_safe_asset_filename(L"..") &&
		!is_safe_asset_filename(L"..\\evil.exe") &&
		!is_safe_asset_filename(L"sub/evil.zip") &&
		!is_safe_asset_filename(L"C:evil.zip") &&
		!is_safe_asset_filename(L"trailingdot."));

	// 4. SHA-256 computation & SHA256SUMS parsing
	wchar_t tempRoot[MAX_PATH] = {};
	GetTempPathW(ARRAYSIZE(tempRoot), tempRoot);
	std::wstring workDir = std::wstring(tempRoot) + L"cth_unit_" + std::to_wstring(GetCurrentProcessId());
	CreateDirectoryW(workDir.c_str(), NULL);

	std::wstring abcPath = workDir + L"\\abc.bin";
	{
		std::ofstream ofs(abcPath, std::ios::binary);
		ofs.write("abc", 3);
	}
	std::wstring actualSha;
	bool shaOk = compute_file_sha256(abcPath, actualSha);
	const std::wstring expectedAbcSha = L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
	check("U16 CNG SHA-256 matches known test vector for 'abc'", shaOk && actualSha == expectedAbcSha);

	std::string sumsMulti =
		"\xEF\xBB\xBF# comment\r\n"
		"0000000000000000000000000000000000000000000000000000000000000000  other.zip\r\n"
		"BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD *./CommandTrayHost-v2.4.0.zip\r\n";
	std::wstring parsedSha;
	check("U17 Parse SHA256SUMS.txt with BOM, uppercase hex, * and ./ prefix",
		parse_expected_sha256(sumsMulti, L"CommandTrayHost-v2.4.0.zip", parsedSha) && parsedSha == expectedAbcSha);

	std::wstring parsedBare;
	check("U18 Parse single-file bare .sha256",
		parse_expected_sha256("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad\n", L"any.zip", parsedBare) &&
		parsedBare == expectedAbcSha);

	std::wstring parsedMiss;
	check("U19 Reject missing filename or invalid hex in SHA256SUMS",
		!parse_expected_sha256(sumsMulti, L"not_present.zip", parsedMiss) &&
		!parse_expected_sha256("zzzz16bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  a.zip", L"a.zip", parsedMiss));

	// 5. Recursive native directory deletion (nested + read-only)
	std::wstring nestedDir = workDir + L"\\a\\b";
	CreateDirectoryW((workDir + L"\\a").c_str(), NULL);
	CreateDirectoryW(nestedDir.c_str(), NULL);
	std::wstring roFile = nestedDir + L"\\ro.txt";
	{
		std::ofstream ofs(roFile, std::ios::binary);
		ofs << "readonly";
	}
	SetFileAttributesW(roFile.c_str(), FILE_ATTRIBUTE_READONLY);
	bool rmOk = remove_directory_recursive(workDir.c_str());
	check("U20 remove_directory_recursive deletes nested dirs & read-only files",
		rmOk && GetFileAttributesW(workDir.c_str()) == INVALID_FILE_ATTRIBUTES);

	std::printf("\n=== UPDATER UNIT SUMMARY: PASSED=%d FAILED=%d ===\n", g_passed, g_failed);
	return g_failed > 0 ? 1 : 0;
}
