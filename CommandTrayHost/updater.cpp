#include "stdafx.h"
#include "updater.h"
#include "utils.hpp"
#include "language.h"
#include "CommandTrayHost.h"

#include <winhttp.h>
#include <bcrypt.h>
#include <algorithm>
#include <cwctype>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

#ifdef _WIN64
#define FOLDER_NAME L"CommandTrayHost-x64"
#else
#if VER_PRODUCTBUILD == 7600
#define FOLDER_NAME L"CommandTrayHost-xp-x86"
#else
#define FOLDER_NAME L"CommandTrayHost-x86"
#endif
#endif

extern std::atomic<int> atom_variable_for_updater;
extern bool skip_prerelease;
extern bool keep_update_history;
extern BOOL isZHCN;

namespace
{
	constexpr size_t kMaxJsonDownloadBytes = 4 * 1024 * 1024;    // 4 MB
	constexpr size_t kMaxZipDownloadBytes = 64 * 1024 * 1024;    // 64 MB

	struct WinHttpHandle
	{
		HINTERNET h = NULL;
		WinHttpHandle() = default;
		explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
		~WinHttpHandle()
		{
			if (h != NULL) WinHttpCloseHandle(h);
		}
		WinHttpHandle(const WinHttpHandle&) = delete;
		WinHttpHandle& operator=(const WinHttpHandle&) = delete;
		operator HINTERNET() const { return h; }
		explicit operator bool() const { return h != NULL; }
	};

	std::wstring ToLowerW(const std::wstring& s)
	{
		std::wstring out = s;
		std::transform(out.begin(), out.end(), out.begin(), [](wchar_t ch) {
			return static_cast<wchar_t>(std::towlower(ch));
		});
		return out;
	}

	bool EndsWithInsensitiveW(const std::wstring& str, const std::wstring& suffix)
	{
		if (str.size() < suffix.size()) return false;
		return ToLowerW(str.substr(str.size() - suffix.size())) == ToLowerW(suffix);
	}

	bool ContainsInsensitiveW(const std::wstring& str, const std::wstring& needle)
	{
		return ToLowerW(str).find(ToLowerW(needle)) != std::wstring::npos;
	}

	bool ParseUnsignedSegment(const std::wstring& s, size_t& pos, uint64_t& outVal)
	{
		if (pos >= s.size() || !std::iswdigit(s[pos])) return false;
		uint64_t val = 0;
		size_t digits = 0;
		while (pos < s.size() && std::iswdigit(s[pos]))
		{
			uint64_t d = static_cast<uint64_t>(s[pos] - L'0');
			if (val > (UINT64_MAX - d) / 10)
			{
				return false;
			}
			val = val * 10 + d;
			++pos;
			++digits;
		}
		if (digits == 0) return false;
		outVal = val;
		return true;
	}

	struct ParsedVersion
	{
		bool valid = false;
		uint64_t parts[4] = { 0, 0, 0, 0 };
		bool hasBuild = false;
		uint64_t build = 0;
		bool isPrereleaseLabel = false; // e.g. -alpha, -beta, -rc
	};

	ParsedVersion ParseVersionString(const std::wstring& raw)
	{
		ParsedVersion pv;
		size_t pos = 0;
		while (pos < raw.size() && std::iswspace(raw[pos])) ++pos;
		if (pos < raw.size() && (raw[pos] == L'v' || raw[pos] == L'V')) ++pos;
		if (pos >= raw.size() || !std::iswdigit(raw[pos])) return pv;

		size_t idx = 0;
		while (idx < 4)
		{
			uint64_t num = 0;
			if (!ParseUnsignedSegment(raw, pos, num)) return pv;
			pv.parts[idx++] = num;
			if (pos < raw.size() && raw[pos] == L'.')
			{
				++pos;
				continue;
			}
			break;
		}
		pv.valid = true;

		if (pos < raw.size())
		{
			// Handle optional historical build suffix: -b123 or b123
			size_t suffixPos = pos;
			if (raw[suffixPos] == L'-' || raw[suffixPos] == L'+' || raw[suffixPos] == L'_')
			{
				++suffixPos;
			}
			if (suffixPos < raw.size() && (raw[suffixPos] == L'b' || raw[suffixPos] == L'B'))
			{
				size_t bPos = suffixPos + 1;
				uint64_t bNum = 0;
				if (ParseUnsignedSegment(raw, bPos, bNum))
				{
					pv.hasBuild = true;
					pv.build = bNum;
					return pv;
				}
			}
			// Any other "-alpha" / "-beta" / "-rc" suffix marks a SemVer prerelease.
			if (raw[pos] == L'-')
			{
				pv.isPrereleaseLabel = true;
			}
		}
		return pv;
	}

	bool CrackUrlParts(
		const std::wstring& url,
		INTERNET_SCHEME& outScheme,
		std::wstring& outHost,
		INTERNET_PORT& outPort,
		std::wstring& outPath,
		bool& outHasCredentials)
	{
		URL_COMPONENTSW uc = {};
		uc.dwStructSize = sizeof(uc);
		uc.dwSchemeLength = static_cast<DWORD>(-1);
		uc.dwHostNameLength = static_cast<DWORD>(-1);
		uc.dwUserNameLength = static_cast<DWORD>(-1);
		uc.dwPasswordLength = static_cast<DWORD>(-1);
		uc.dwUrlPathLength = static_cast<DWORD>(-1);
		uc.dwExtraInfoLength = static_cast<DWORD>(-1);

		if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc))
		{
			return false;
		}
		if (uc.lpszHostName == NULL || uc.dwHostNameLength == 0)
		{
			return false;
		}

		outScheme = uc.nScheme;
		outHost.assign(uc.lpszHostName, uc.dwHostNameLength);
		outPort = uc.nPort;
		outHasCredentials = (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0);
		outPath.clear();
		if (uc.lpszUrlPath && uc.dwUrlPathLength > 0)
		{
			outPath.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
		}
		if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0)
		{
			outPath.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
		}
		if (outPath.empty())
		{
			outPath = L"/";
		}
		return true;
	}

	HINTERNET OpenWinHttpSession()
	{
		std::wstring ua = L"CommandTrayHost/" VERSION_NUMS;
		HINTERNET hSession = WinHttpOpen(
			ua.c_str(),
			WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
			WINHTTP_NO_PROXY_NAME,
			WINHTTP_NO_PROXY_BYPASS,
			0
		);
		if (hSession == NULL)
		{
			// Fallback for older Windows builds without WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY.
			hSession = WinHttpOpen(
				ua.c_str(),
				WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
				WINHTTP_NO_PROXY_NAME,
				WINHTTP_NO_PROXY_BYPASS,
				0
			);
		}
		if (hSession != NULL)
		{
			WinHttpSetTimeouts(hSession, 10000, 15000, 30000, 30000);
			// Require TLS 1.2+ (enable TLS 1.3 when supported by the OS).
			DWORD tls12_13 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000 /* WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 */;
			if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls12_13, sizeof(tls12_13)))
			{
				DWORD tls12 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
				WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls12, sizeof(tls12));
			}
		}
		return hSession;
	}

	bool WinHttpExecuteGet(
		const std::wstring& url,
		const wchar_t* extraHeaders,
		bool enforceTrustedHost,
		size_t maxBytes,
		std::string* outMemory,
		const std::wstring* outFilePath,
		DWORD& outHttpStatus)
	{
		outHttpStatus = 0;
		if (enforceTrustedHost && !is_trusted_download_url(url))
		{
			return false;
		}

		INTERNET_SCHEME scheme = INTERNET_SCHEME_HTTP;
		std::wstring host;
		INTERNET_PORT port = 0;
		std::wstring path;
		bool hasCreds = false;
		if (!CrackUrlParts(url, scheme, host, port, path, hasCreds) || hasCreds)
		{
			return false;
		}
		if (enforceTrustedHost && scheme != INTERNET_SCHEME_HTTPS)
		{
			return false;
		}

		WinHttpHandle hSession(OpenWinHttpSession());
		if (!hSession) return false;

		WinHttpHandle hConnect(WinHttpConnect(hSession, host.c_str(), port, 0));
		if (!hConnect) return false;

		DWORD reqFlags = (scheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
		WinHttpHandle hRequest(WinHttpOpenRequest(
			hConnect,
			L"GET",
			path.c_str(),
			NULL,
			WINHTTP_NO_REFERER,
			WINHTTP_DEFAULT_ACCEPT_TYPES,
			reqFlags
		));
		if (!hRequest) return false;

		DWORD disableFeatures = WINHTTP_DISABLE_COOKIES;
		WinHttpSetOption(hRequest, WINHTTP_OPTION_DISABLE_FEATURE, &disableFeatures, sizeof(disableFeatures));

		// Default redirect policy follows HTTPS->HTTPS and blocks HTTPS->HTTP downgrade.
		DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_DEFAULT;
		WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

		if (extraHeaders && extraHeaders[0] != L'\0')
		{
			WinHttpAddRequestHeaders(hRequest, extraHeaders, static_cast<DWORD>(-1L), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
		}

		if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
		{
			return false;
		}
		if (!WinHttpReceiveResponse(hRequest, NULL))
		{
			return false;
		}

		// Verify final redirected URL is still trusted before reading any bytes.
		if (enforceTrustedHost)
		{
			DWORD finalUrlBytes = 0;
			WinHttpQueryOption(hRequest, WINHTTP_OPTION_URL, NULL, &finalUrlBytes);
			if (finalUrlBytes >= sizeof(wchar_t))
			{
				std::wstring finalUrl(finalUrlBytes / sizeof(wchar_t), L'\0');
				if (WinHttpQueryOption(hRequest, WINHTTP_OPTION_URL, &finalUrl[0], &finalUrlBytes))
				{
					while (!finalUrl.empty() && finalUrl.back() == L'\0') finalUrl.pop_back();
					if (!is_trusted_download_url(finalUrl))
					{
						return false;
					}
				}
			}
		}

		DWORD statusSize = sizeof(outHttpStatus);
		if (!WinHttpQueryHeaders(
			hRequest,
			WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
			WINHTTP_HEADER_NAME_BY_INDEX,
			&outHttpStatus,
			&statusSize,
			WINHTTP_NO_HEADER_INDEX) || outHttpStatus != 200)
		{
			return false;
		}

		HANDLE hFile = INVALID_HANDLE_VALUE;
		std::wstring partPath;
		if (outFilePath != nullptr)
		{
			partPath = *outFilePath + L".part";
			hFile = CreateFileW(partPath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
			if (hFile == INVALID_HANDLE_VALUE)
			{
				return false;
			}
		}
		if (outMemory != nullptr)
		{
			outMemory->clear();
		}

		bool ok = true;
		size_t totalBytes = 0;
		std::vector<char> buf(65536);

		for (;;)
		{
			DWORD avail = 0;
			if (!WinHttpQueryDataAvailable(hRequest, &avail))
			{
				ok = false;
				break;
			}
			if (avail == 0)
			{
				break;
			}
			while (avail > 0)
			{
				DWORD toRead = static_cast<DWORD>((std::min)(static_cast<size_t>(avail), buf.size()));
				DWORD readNow = 0;
				if (!WinHttpReadData(hRequest, buf.data(), toRead, &readNow))
				{
					ok = false;
					break;
				}
				if (readNow == 0)
				{
					break;
				}
				if (totalBytes + readNow > maxBytes)
				{
					ok = false;
					break;
				}
				totalBytes += readNow;
				if (outMemory != nullptr)
				{
					outMemory->append(buf.data(), readNow);
				}
				if (hFile != INVALID_HANDLE_VALUE)
				{
					DWORD written = 0;
					if (!WriteFile(hFile, buf.data(), readNow, &written, NULL) || written != readNow)
					{
						ok = false;
						break;
					}
				}
				avail -= readNow;
			}
			if (!ok) break;
		}

		if (hFile != INVALID_HANDLE_VALUE)
		{
			CloseHandle(hFile);
			hFile = INVALID_HANDLE_VALUE;
			if (ok)
			{
				if (!MoveFileExW(partPath.c_str(), outFilePath->c_str(), MOVEFILE_REPLACE_EXISTING))
				{
					DeleteFileW(partPath.c_str());
					ok = false;
				}
			}
			else
			{
				DeleteFileW(partPath.c_str());
			}
		}

		return ok;
	}

	struct SelectedReleaseAssets
	{
		std::wstring zipName;
		std::wstring zipUrl;
		std::wstring checksumName;
		std::wstring checksumUrl;
	};

	bool SelectReleaseAssets(const nlohmann::json& assetsArray, SelectedReleaseAssets& out)
	{
		out = SelectedReleaseAssets{};
		if (!assetsArray.is_array() || assetsArray.empty()) return false;

#ifdef _WIN64
		const std::wstring preferredArch = L"x64";
#else
		const std::wstring preferredArch = L"x86";
#endif

		int bestScore = -1;
		for (const auto& asset : assetsArray)
		{
			if (!asset.is_object()) continue;
			std::string nameA = asset.value("name", std::string());
			std::string urlA = asset.value("browser_download_url", std::string());
			if (nameA.empty() || urlA.empty()) continue;

			std::wstring nameW = utf8_to_wstring(nameA);
			std::wstring urlW = utf8_to_wstring(urlA);
			if (!is_safe_asset_filename(nameW) || !is_trusted_download_url(urlW))
			{
				continue;
			}

			if (EndsWithInsensitiveW(nameW, L".zip"))
			{
				int score = 10;
				if (ContainsInsensitiveW(nameW, preferredArch))
				{
					score += 20;
				}
#if VER_PRODUCTBUILD == 7600
				if (ContainsInsensitiveW(nameW, L"xp")) score += 10;
#else
				if (ContainsInsensitiveW(nameW, L"xp")) score -= 5;
#endif
				if (score > bestScore)
				{
					bestScore = score;
					out.zipName = nameW;
					out.zipUrl = urlW;
				}
			}
		}

		if (out.zipName.empty() || out.zipUrl.empty())
		{
			return false;
		}

		// Optional companion checksum file: prefer exact <zipName>.sha256, else SHA256SUMS.txt / sha256sums.txt
		std::wstring exactSidecar = ToLowerW(out.zipName + L".sha256");
		for (const auto& asset : assetsArray)
		{
			if (!asset.is_object()) continue;
			std::string nameA = asset.value("name", std::string());
			std::string urlA = asset.value("browser_download_url", std::string());
			if (nameA.empty() || urlA.empty()) continue;

			std::wstring nameW = utf8_to_wstring(nameA);
			std::wstring urlW = utf8_to_wstring(urlA);
			if (!is_safe_asset_filename(nameW) || !is_trusted_download_url(urlW))
			{
				continue;
			}
			std::wstring lowerName = ToLowerW(nameW);
			if (lowerName == exactSidecar)
			{
				out.checksumName = nameW;
				out.checksumUrl = urlW;
				break;
			}
			if (out.checksumUrl.empty() &&
				(lowerName == L"sha256sums.txt" || lowerName == L"sha256sums" || lowerName == L"checksums.txt"))
			{
				out.checksumName = nameW;
				out.checksumUrl = urlW;
			}
		}

		return true;
	}

	bool IsFileReadyForRead(const std::wstring& path)
	{
		HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h == INVALID_HANDLE_VALUE) return false;
		LARGE_INTEGER sz = {};
		BOOL gotSize = GetFileSizeEx(h, &sz);
		CloseHandle(h);
		return gotSize != FALSE && sz.QuadPart > 0;
	}
}

bool remove_directory_recursive(PCWSTR dirPath)
{
	if (dirPath == NULL || dirPath[0] == L'\0') return false;

	DWORD attrs = GetFileAttributesW(dirPath);
	if (attrs == INVALID_FILE_ATTRIBUTES)
	{
		DWORD err = GetLastError();
		return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND);
	}

	if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
	{
		if (attrs & FILE_ATTRIBUTE_READONLY)
		{
			SetFileAttributesW(dirPath, attrs & ~FILE_ATTRIBUTE_READONLY);
		}
		return DeleteFileW(dirPath) != FALSE;
	}

	// Never traverse into NTFS reparse points / junctions / symlinks.
	if (attrs & FILE_ATTRIBUTE_REPARSE_POINT)
	{
		if (attrs & FILE_ATTRIBUTE_READONLY)
		{
			SetFileAttributesW(dirPath, attrs & ~FILE_ATTRIBUTE_READONLY);
		}
		return RemoveDirectoryW(dirPath) != FALSE;
	}

	std::wstring base(dirPath);
	while (!base.empty() && (base.back() == L'\\' || base.back() == L'/'))
	{
		base.pop_back();
	}
	if (base.empty()) return false;

	bool allOk = true;
	WIN32_FIND_DATAW fd = {};
	std::wstring pattern = base + L"\\*";
	HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
	if (hFind != INVALID_HANDLE_VALUE)
	{
		do
		{
			if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
			{
				continue;
			}
			std::wstring child = base + L"\\" + fd.cFileName;
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			{
				if (!remove_directory_recursive(child.c_str()))
				{
					allOk = false;
				}
			}
			else
			{
				if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
				{
					SetFileAttributesW(child.c_str(), fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
				}
				if (!DeleteFileW(child.c_str()))
				{
					allOk = false;
				}
			}
		} while (FindNextFileW(hFind, &fd));
		FindClose(hFind);
	}

	if (attrs & FILE_ATTRIBUTE_READONLY)
	{
		SetFileAttributesW(base.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY);
	}
	if (!RemoveDirectoryW(base.c_str()))
	{
		allOk = false;
	}
	return allOk;
}

bool is_new_version(const std::wstring& tag_name, const std::wstring& current_version)
{
	ParsedVersion remote = ParseVersionString(tag_name);
	ParsedVersion local = ParseVersionString(current_version);
	if (!remote.valid || !local.valid)
	{
		return false;
	}

	for (int i = 0; i < 4; ++i)
	{
		if (remote.parts[i] != local.parts[i])
		{
			return remote.parts[i] > local.parts[i];
		}
	}

	// Same numeric tuple: handle historical -b<N> builds and SemVer prerelease labels.
	if (remote.hasBuild || local.hasBuild)
	{
		if (remote.hasBuild && local.hasBuild)
		{
			return remote.build > local.build;
		}
		if (remote.hasBuild && !local.hasBuild)
		{
			// Historical AppVeyor scheme: 2.3.4-b5 is newer than base 2.3.4 when build > 0.
			return remote.build > 0 && !remote.isPrereleaseLabel;
		}
		// local has -b<N>, remote has no build suffix (same tuple)
		return false;
	}

	if (remote.isPrereleaseLabel != local.isPrereleaseLabel)
	{
		// Final release (no prerelease label) is newer than prerelease of same version.
		return !remote.isPrereleaseLabel && local.isPrereleaseLabel;
	}

	return false;
}

bool is_trusted_download_url(const std::wstring& url)
{
	INTERNET_SCHEME scheme = INTERNET_SCHEME_HTTP;
	std::wstring host;
	INTERNET_PORT port = 0;
	std::wstring path;
	bool hasCreds = false;
	if (!CrackUrlParts(url, scheme, host, port, path, hasCreds))
	{
		return false;
	}
	if (scheme != INTERNET_SCHEME_HTTPS || hasCreds)
	{
		return false;
	}
	if (port != INTERNET_DEFAULT_HTTPS_PORT && port != 0)
	{
		return false;
	}

	std::wstring lowerHost = ToLowerW(host);
	static const wchar_t* const kAllowedHosts[] = {
		L"github.com",
		L"api.github.com",
		L"objects.githubusercontent.com",
		L"release-assets.githubusercontent.com",
		L"github-releases.githubusercontent.com",
		L"codeload.github.com",
	};
	for (const wchar_t* allowed : kAllowedHosts)
	{
		if (lowerHost == allowed)
		{
			return true;
		}
	}
	return false;
}

bool is_safe_asset_filename(const std::wstring& filename)
{
	if (filename.empty() || filename.size() > 200) return false;
	if (filename == L"." || filename == L"..") return false;
	if (filename.back() == L' ' || filename.back() == L'.') return false;
	for (wchar_t ch : filename)
	{
		if (ch < 0x20 || ch == L'\\' || ch == L'/' || ch == L':' ||
			ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|')
		{
			return false;
		}
	}
	if (filename.find(L"..") != std::wstring::npos) return false;
	return true;
}

bool compute_file_sha256(const std::wstring& filePath, std::wstring& outHexLower)
{
	outHexLower.clear();
	HANDLE hFile = CreateFileW(filePath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		return false;
	}

	BCRYPT_ALG_HANDLE hAlg = NULL;
	BCRYPT_HASH_HANDLE hHash = NULL;
	bool ok = false;

	if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0)
	{
		DWORD hashObjLen = 0, dataLen = 0, hashLen = 0;
		if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjLen), sizeof(hashObjLen), &dataLen, 0) >= 0 &&
			BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &dataLen, 0) >= 0 &&
			hashLen == 32)
		{
			std::vector<UCHAR> hashObj(hashObjLen);
			std::vector<UCHAR> digest(hashLen);
			if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjLen, NULL, 0, 0) >= 0)
			{
				std::vector<UCHAR> buf(65536);
				DWORD bytesRead = 0;
				ok = true;
				while (ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &bytesRead, NULL))
				{
					if (bytesRead == 0) break;
					if (BCryptHashData(hHash, buf.data(), bytesRead, 0) < 0)
					{
						ok = false;
						break;
					}
				}
				if (ok && BCryptFinishHash(hHash, digest.data(), hashLen, 0) >= 0)
				{
					static const wchar_t kHex[] = L"0123456789abcdef";
					outHexLower.reserve(64);
					for (UCHAR b : digest)
					{
						outHexLower.push_back(kHex[(b >> 4) & 0x0F]);
						outHexLower.push_back(kHex[b & 0x0F]);
					}
				}
				else
				{
					ok = false;
				}
				BCryptDestroyHash(hHash);
			}
		}
		BCryptCloseAlgorithmProvider(hAlg, 0);
	}

	CloseHandle(hFile);
	return ok;
}

bool parse_expected_sha256(const std::string& sumsContent, const std::wstring& assetName, std::wstring& outHexLower)
{
	outHexLower.clear();
	std::wstring targetLower = ToLowerW(assetName);

	auto isValidHex64 = [](const std::string& s) -> bool {
		if (s.size() != 64) return false;
		for (char c : s)
		{
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
			{
				return false;
			}
		}
		return true;
	};

	std::string singleBareHash;
	size_t nonEmptyLines = 0;
	size_t start = 0;

	while (start < sumsContent.size())
	{
		size_t end = sumsContent.find('\n', start);
		if (end == std::string::npos) end = sumsContent.size();
		std::string line = sumsContent.substr(start, end - start);
		start = (end < sumsContent.size()) ? (end + 1) : sumsContent.size();

		// Trim leading/trailing whitespace & optional UTF-8 BOM
		if (line.size() >= 3 &&
			static_cast<unsigned char>(line[0]) == 0xEF &&
			static_cast<unsigned char>(line[1]) == 0xBB &&
			static_cast<unsigned char>(line[2]) == 0xBF)
		{
			line.erase(0, 3);
		}
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
		size_t firstNonWs = line.find_first_not_of(" \t");
		if (firstNonWs == std::string::npos) continue;
		line.erase(0, firstNonWs);
		if (line.empty() || line[0] == '#') continue;

		++nonEmptyLines;
		size_t ws = line.find_first_of(" \t");
		if (ws == std::string::npos)
		{
			if (isValidHex64(line))
			{
				singleBareHash = line;
			}
			continue;
		}

		std::string hashToken = line.substr(0, ws);
		if (!isValidHex64(hashToken)) continue;

		size_t nameStart = line.find_first_not_of(" \t", ws);
		if (nameStart == std::string::npos) continue;
		std::string fileToken = line.substr(nameStart);
		if (!fileToken.empty() && fileToken[0] == '*') fileToken.erase(0, 1);

		// Compare by basename so "./foo.zip" or "dist/foo.zip" matches "foo.zip".
		size_t slash = fileToken.find_last_of("\\/");
		if (slash != std::string::npos) fileToken = fileToken.substr(slash + 1);

		if (ToLowerW(utf8_to_wstring(fileToken)) == targetLower)
		{
			outHexLower = ToLowerW(utf8_to_wstring(hashToken));
			return true;
		}
	}

	if (nonEmptyLines == 1 && !singleBareHash.empty())
	{
		outHexLower = ToLowerW(utf8_to_wstring(singleBareHash));
		return true;
	}

	return false;
}

bool unzip(BSTR source, BSTR dest)
{
	HRESULT hResult;
	IShellDispatch* pISD = NULL;
	Folder* pToFolder = NULL;
	VARIANT vDir, vFile, vOpt;
	bool ret = false;

	hResult = CoCreateInstance(CLSID_Shell, NULL, CLSCTX_INPROC_SERVER, IID_IShellDispatch, (void**)&pISD);
	if (SUCCEEDED(hResult) && pISD != NULL)
	{
		VariantInit(&vDir);
		vDir.vt = VT_BSTR;
		vDir.bstrVal = dest;
		hResult = pISD->NameSpace(vDir, &pToFolder);

		if (SUCCEEDED(hResult) && pToFolder != NULL)
		{
			Folder* pFromFolder = NULL;
			VariantInit(&vFile);
			vFile.vt = VT_BSTR;
			vFile.bstrVal = source;
			hResult = pISD->NameSpace(vFile, &pFromFolder);
			if (SUCCEEDED(hResult) && pFromFolder != NULL)
			{
				FolderItems* fi = NULL;
				hResult = pFromFolder->Items(&fi);
				if (SUCCEEDED(hResult) && fi != NULL)
				{
					VariantInit(&vOpt);
					vOpt.vt = VT_I4;
					vOpt.lVal = FOF_NO_UI;

					VARIANT newV;
					VariantInit(&newV);
					newV.vt = VT_DISPATCH;
					newV.pdispVal = fi;
					hResult = pToFolder->CopyHere(newV, vOpt);
					if (SUCCEEDED(hResult))
					{
						ret = true;
					}
					fi->Release();
				}
				pFromFolder->Release();
			}
			pToFolder->Release();
		}
		pISD->Release();
	}
	return ret;
}

struct ComInit
{
	HRESULT hr;
	int ret;
	int last_atom_updater;
	ComInit() : hr(::CoInitialize(nullptr)), ret(0), last_atom_updater(atom_variable_for_updater.exchange(1))
	{
		LOGMESSAGE(L"CoInitialize\n");
	}
	void SetRet(const int _ret) { ret = _ret; }
	~ComInit()
	{
		if (SUCCEEDED(hr)) ::CoUninitialize();
		if (0 == ret)
		{
			int result = msg_prompt(
				isZHCN ? L"更新已经完成，是否现在就启动新版本？也可以之后手动重启\n\n" :
				utf8_to_wstring(translate("Update done! Restart CommandTrayHost Now?\n\n")).c_str(),
				isZHCN ? L"更新完成" : L"Update finished",
				MB_YESNO);
			if (result == IDYES)
			{
				extern HWND hWnd;
				PostMessage(hWnd, WM_COMMAND, WM_TASKBARNOTIFY_MENUITEM_FORCE_RESTART, NULL);
			}
		}
		else if (-3 == ret)
		{
			// user clicked No button
		}
		else if (10 == ret)
		{
			// filename is not CommandTrayHost.exe
		}
#if VER_PRODUCTBUILD == 7600
		else if (99 == ret)
		{
			// Windows XP
		}
#endif
		else if (ret < 0)
		{
			if (last_atom_updater)
			{
				msg_prompt(L"There is no new version available", L"No updates");
			}
		}
		else
		{
			if (last_atom_updater)
			{
				msg_prompt((L"Updater error code: " + std::to_wstring(ret)).c_str(), L"Update error!");
			}
		}
		atom_variable_for_updater.store(-1);
		LOGMESSAGE(L"CoUninitialize\n");
	}
};

DWORD WINAPI CheckGithub(LPVOID lpParam)
{
	ComInit init;
	const std::wstring apiUrl(reinterpret_cast<PCWSTR>(lpParam));

	DWORD ret = 0;
	const int max_try_times = 5;
	nlohmann::json js;

	for (int i = 0; i < max_try_times; i++)
	{
		if (i) Sleep(15000);

		std::string js_str;
		DWORD httpStatus = 0;
#if VER_PRODUCTBUILD == 7600
		const bool enforceApiHttps = false;
#else
		const bool enforceApiHttps = true;
#endif
		if (!WinHttpExecuteGet(
			apiUrl,
			L"Accept: application/vnd.github+json\r\n",
			enforceApiHttps,
			kMaxJsonDownloadBytes,
			&js_str,
			nullptr,
			httpStatus))
		{
			LOGMESSAGE(L"ERROR: WinHTTP request failed. HTTP status: %u\n", httpStatus);
			ret = (httpStatus == 0) ? 1 : 2;
			init.SetRet(static_cast<int>(ret));
			continue;
		}

		try
		{
			js = nlohmann::json::parse(js_str);
			ret = 0;
			init.SetRet(0);
		}
		catch (...)
		{
			ret = 3;
			init.SetRet(3);
			continue;
		}
		break;
	}

	if (ret) return ret;

	if (js.is_structured() && js.is_array())
	{
		for (auto& j : js)
		{
			if (j.is_structured() && j.is_object())
			{
				std::wstring tag_name, body;
				bool prerelease = false;
				SelectedReleaseAssets selected;
				try
				{
					tag_name = utf8_to_wstring(j.at("tag_name").get<std::string>());
					prerelease = j.value("prerelease", false);
					if (!SelectReleaseAssets(j.at("assets"), selected))
					{
						ret = 5;
						init.SetRet(5);
						continue;
					}
					std::string body_A = j.value("body", std::string());
					const char* start_tag = isZHCN ? "<--zh-CN-->" : "<--en-US-->";
					const char* end_tag = isZHCN ? "<++zh-CN++>" : "<++en-US++>";
					auto pos_st = body_A.find(start_tag);
					auto pos_ed = body_A.find(end_tag);
					if (pos_st != std::string::npos && pos_ed != std::string::npos)
					{
						size_t start_pos = pos_st + strlen(start_tag);
						while (start_pos < pos_ed && (body_A[start_pos] == '\r' || body_A[start_pos] == '\n'))
						{
							start_pos++;
						}
						if (pos_ed > start_pos)
						{
							body_A = body_A.substr(start_pos, pos_ed - start_pos);
						}
					}
					body = utf8_to_wstring(body_A);
				}
				catch (...)
				{
					msg_prompt(L"github json parse error", L"update error");
					ret = 5;
					init.SetRet(5);
					break;
				}

				if (!is_new_version(tag_name))
				{
					ret = -1;
					init.SetRet(-1);
					break;
				}

				if (prerelease && skip_prerelease)
				{
					ret = -2;
					init.SetRet(-2);
					continue;
				}

#if VER_PRODUCTBUILD == 7600
				init.SetRet(99);
				msg_prompt(
					(L"New version found!\n\nWindows XP cannot automatically download https from github, you need to do it by yourself.\n\n" + body).c_str(),
					tag_name.c_str(),
					MB_ICONINFORMATION);
				return 99;
#endif

				int result = msg_prompt(
					isZHCN ? (L"发现新版本! 是否要下载？\n\n" + body).c_str() :
					(utf8_to_wstring(translate("New version found! Download?\n\n")) + body).c_str(),
					tag_name.c_str(),
					MB_YESNO);
				if (result == IDNO)
				{
					init.SetRet(-3);
					return static_cast<DWORD>(-3);
				}

				extern TCHAR szPathToExeDir[MAX_PATH * 10];
				std::wstring tempDir = std::wstring(szPathToExeDir) + L"\\" UPDATE_TEMP_DIR;
				if (!keep_update_history && PathIsDirectoryW(tempDir.c_str()))
				{
					remove_directory_recursive(tempDir.c_str());
				}
				if (FALSE == PathIsDirectoryW(tempDir.c_str()))
				{
					CreateDirectoryW(tempDir.c_str(), NULL);
				}
				if (FALSE == PathIsDirectoryW(tempDir.c_str()))
				{
					msg_prompt(L"cannot create " UPDATE_TEMP_DIR, L"updater error!", MB_ICONERROR);
					ret = 6;
					init.SetRet(6);
					break;
				}

				std::wstring zipLocalPath = tempDir + L"\\" + selected.zipName;
				for (int k = 0; k < max_try_times; k++)
				{
					if (k) Sleep(5000);
					DWORD dlStatus = 0;
					if (WinHttpExecuteGet(
						selected.zipUrl,
						NULL,
						true,
						kMaxZipDownloadBytes,
						nullptr,
						&zipLocalPath,
						dlStatus))
					{
						ret = 0;
						init.SetRet(0);
						break;
					}
					ret = (dlStatus == 0) ? 7 : 8;
					init.SetRet(static_cast<int>(ret));
				}

				if (ret != 0) break;

				// If release provides a checksum file (SHA256SUMS.txt or <zip>.sha256), enforce SHA-256 verification.
				if (!selected.checksumUrl.empty())
				{
					std::string sumsText;
					DWORD sumStatus = 0;
					std::wstring expectedHash;
					std::wstring actualHash;
					bool hashOk =
						WinHttpExecuteGet(selected.checksumUrl, NULL, true, kMaxJsonDownloadBytes, &sumsText, nullptr, sumStatus) &&
						parse_expected_sha256(sumsText, selected.zipName, expectedHash) &&
						compute_file_sha256(zipLocalPath, actualHash) &&
						(expectedHash == actualHash);
					if (!hashOk)
					{
						DeleteFileW(zipLocalPath.c_str());
						msg_prompt(
							isZHCN ? L"更新包 SHA-256 校验失败，已中止更新。" : L"Update archive SHA-256 verification failed. Update aborted.",
							isZHCN ? L"安全校验失败" : L"Security verification failed",
							MB_OK | MB_ICONERROR);
						ret = 11;
						init.SetRet(11);
						break;
					}
				}

				std::wstring zipSrcArg = zipLocalPath + L"\\";
				std::wstring dstDirArg = tempDir + L"\\";
				BSTR zipfilename = SysAllocString(zipSrcArg.c_str());
				BSTR dst_dir = SysAllocString(dstDirArg.c_str());
				bool unzipped = unzip(zipfilename, dst_dir);
				SysFreeString(zipfilename);
				SysFreeString(dst_dir);

				std::wstring candidateNested = tempDir + L"\\" FOLDER_NAME L"\\CommandTrayHost.exe";
				std::wstring candidateFlat = tempDir + L"\\CommandTrayHost.exe";
				std::wstring extractedExe;

				if (unzipped)
				{
					// Wait deterministically for Shell CopyHere extraction to complete and release file handles.
					for (int waitIdx = 0; waitIdx < 75; ++waitIdx)
					{
						if (IsFileReadyForRead(candidateNested))
						{
							extractedExe = candidateNested;
							break;
						}
						if (IsFileReadyForRead(candidateFlat))
						{
							extractedExe = candidateFlat;
							break;
						}
						Sleep(200);
					}
				}

				if (extractedExe.empty())
				{
					ret = 9;
					init.SetRet(9);
					break;
				}

				extern TCHAR szPathToExe[MAX_PATH * 10];
				PCWSTR exe_name_pointer = wcsrchr(szPathToExe, L'\\');
				if (exe_name_pointer != NULL && _wcsicmp(exe_name_pointer + 1, L"CommandTrayHost.exe") == 0)
				{
					std::wstring backupExe = tempDir + L"\\CommandTrayHost-" VERSION_NUMS L".exe";
					if (PathFileExistsW(backupExe.c_str()))
					{
						DeleteFileW(backupExe.c_str());
					}
					if (!MoveFileExW(szPathToExe, backupExe.c_str(), MOVEFILE_REPLACE_EXISTING))
					{
						ret = 12;
						init.SetRet(12);
						break;
					}
					if (!MoveFileExW(extractedExe.c_str(), szPathToExe, MOVEFILE_REPLACE_EXISTING))
					{
						// Roll back to previous binary so installation is never left broken.
						MoveFileExW(backupExe.c_str(), szPathToExe, MOVEFILE_REPLACE_EXISTING);
						ret = 12;
						init.SetRet(12);
						break;
					}
					ret = 0;
					init.SetRet(0);
					break;
				}
				else
				{
					msg_prompt(L"Update download and unzip done.\n\n"
						L"Filename is not CommandTrayHost.exe,"
						L" you need to copy and rename by hand",
						L"update error",
						MB_ICONERROR);
					ret = 10;
					init.SetRet(10);
					break;
				}
			}
			else
			{
				ret = 4;
				init.SetRet(4);
			}
			if (ret == 0) break;
		}
	}
	return ret;
}

BOOL UpdaterChecker(PCWSTR lpUrl, HANDLE& hThread)
{
	static std::atomic<bool> atom_variable_for_msg{ false };
	if (atom_variable_for_updater.load() > 0)
	{
		if (!atom_variable_for_msg.exchange(true))
		{
			msg_prompt(L"Updater is already running!", L"Updater is running");
			atom_variable_for_msg.store(false);
		}
		return TRUE;
	}
	hThread = CreateThread(NULL,
		0,
		(LPTHREAD_START_ROUTINE)CheckGithub,
		const_cast<LPVOID>(reinterpret_cast<LPCVOID>(lpUrl)),
		0,
		NULL);
	if (hThread == NULL)
	{
		return FALSE;
	}
	return TRUE;
}
