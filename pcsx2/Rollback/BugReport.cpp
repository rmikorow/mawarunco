// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Rollback/BugReport.h"

#include "BuildVersion.h"
#include "Config.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include "fmt/format.h"

#include "zip.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <map>

namespace BugReport
{
	static constexpr size_t KEEP_REPORTS = 3; // older report zips are deleted
	static constexpr size_t LOGS = 3; // newest emulogs and performance reports
	static constexpr size_t LOG_HEAD = 1u << 20; // a long log keeps its start (system, settings) ...
	static constexpr size_t LOG_TAIL = 5u << 20; // ... and its end (where the problem happened)
	static constexpr std::time_t DUMP_MAX_AGE = 14 * 24 * 60 * 60;
	static constexpr int MANIFEST_FORMAT = 1;

	/// SHA-256 (FIPS 180-4) as lower-case hex, for the manifest.
	static std::string Sha256Hex(std::string_view data)
	{
		static constexpr u32 K[64] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
			0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
			0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
			0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138,
			0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70,
			0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
			0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa,
			0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
		u32 h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
		auto rotr = [](u32 x, int n) { return (x >> n) | (x << (32 - n)); };
		std::string msg(data);
		const u64 bits = static_cast<u64>(data.size()) * 8;
		msg.push_back(static_cast<char>(0x80));
		while (msg.size() % 64 != 56)
			msg.push_back('\0');
		for (int i = 7; i >= 0; i--)
			msg.push_back(static_cast<char>((bits >> (i * 8)) & 0xff));
		for (size_t chunk = 0; chunk < msg.size(); chunk += 64)
		{
			u32 w[64];
			for (int i = 0; i < 16; i++)
			{
				const unsigned char* p = reinterpret_cast<const unsigned char*>(msg.data() + chunk + i * 4);
				w[i] = (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]);
			}
			for (int i = 16; i < 64; i++)
			{
				const u32 s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
				const u32 s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
				w[i] = w[i - 16] + s0 + w[i - 7] + s1;
			}
			u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
			for (int i = 0; i < 64; i++)
			{
				const u32 t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
				const u32 t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
				hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
			}
			h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
		}
		std::string hex;
		for (u32 v : h)
			hex += fmt::format("{:08x}", v);
		return hex;
	}

	static bool IsWordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

	static std::string EnvVar(const char* name)
	{
		const char* v = std::getenv(name);
		return v ? std::string(v) : std::string();
	}

	/// Replaces every whole-word, case-insensitive occurrence of `word` (at least 3 characters).
	static void ReplaceWord(std::string& s, const std::string& word, std::string_view with)
	{
		if (word.size() < 3)
			return;
		size_t pos = 0;
		while (pos + word.size() <= s.size())
		{
			if (StringUtil::Strncasecmp(s.data() + pos, word.data(), word.size()) == 0 &&
				(pos == 0 || !IsWordChar(s[pos - 1])) &&
				(pos + word.size() == s.size() || !IsWordChar(s[pos + word.size()])))
			{
				s.replace(pos, word.size(), with);
				pos += with.size();
			}
			else
			{
				pos++;
			}
		}
	}

	/// "C:\Users\<name>" (either slash, any case) -> "%USERPROFILE%".
	static void ReplaceUserFolders(std::string& s)
	{
		size_t pos = 0;
		while ((pos = s.find(':', pos)) != std::string::npos)
		{
			const size_t users = pos + 1;
			if (pos > 0 && std::isalpha(static_cast<unsigned char>(s[pos - 1])) && users + 7 <= s.size() &&
				(s[users] == '\\' || s[users] == '/') && StringUtil::Strncasecmp(s.data() + users + 1, "users", 5) == 0 &&
				(s[users + 6] == '\\' || s[users + 6] == '/'))
			{
				size_t end = users + 7;
				while (end < s.size() && s[end] != '\\' && s[end] != '/' && s[end] != '"' && s[end] != '\'' &&
					   s[end] != '\r' && s[end] != '\n')
					end++;
				s.replace(pos - 1, end - (pos - 1), "%USERPROFILE%");
				pos = pos - 1 + 13;
			}
			else
			{
				pos++;
			}
		}
	}

	/// IPv4 addresses -> "<ip1>", "<ip2>", ... (the same address keeps its number, so peers stay distinguishable).
	/// Loopback and 0.0.0.0 are kept. Version numbers (more than four parts, or a letter or dot before them) stay.
	static void ReplaceAddresses(std::string& s)
	{
		std::map<std::string, int> numbers;
		std::string out;
		out.reserve(s.size());
		size_t i = 0;
		while (i < s.size())
		{
			const char c = s[i];
			if (!std::isdigit(static_cast<unsigned char>(c)) || (i > 0 && (IsWordChar(s[i - 1]) || s[i - 1] == '.')))
			{
				out.push_back(c);
				i++;
				continue;
			}
			size_t j = i;
			int parts = 0;
			bool ok = true;
			while (parts < 4)
			{
				size_t k = j;
				int value = 0;
				while (k < s.size() && k - j < 4 && std::isdigit(static_cast<unsigned char>(s[k])))
					value = value * 10 + (s[k++] - '0');
				if (k == j || k - j > 3 || value > 255)
				{
					ok = false;
					break;
				}
				j = k;
				parts++;
				if (parts < 4)
				{
					if (j >= s.size() || s[j] != '.')
					{
						ok = false;
						break;
					}
					j++;
				}
			}
			// Not followed by more digits/parts ("1.2.3.4.5") or letters.
			if (ok && j < s.size() &&
				(IsWordChar(s[j]) || (s[j] == '.' && j + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[j + 1])))))
				ok = false;
			if (!ok)
			{
				// Copy the whole run of digits so its tail is not taken for the start of an address.
				while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i])))
					out.push_back(s[i++]);
				continue;
			}
			const std::string address = s.substr(i, j - i);
			if (address.starts_with("127.") || address == "0.0.0.0")
			{
				out += address;
			}
			else
			{
				auto it = numbers.find(address);
				if (it == numbers.end())
					it = numbers.emplace(address, static_cast<int>(numbers.size()) + 1).first;
				out += fmt::format("<ip{}>", it->second);
			}
			i = j;
		}
		s = std::move(out);
	}

	std::string Sanitize(std::string_view text)
	{
		std::string s(text);
		ReplaceUserFolders(s);
		ReplaceAddresses(s);
		// The computer name first: it often contains the user name ("NAME-PC").
		ReplaceWord(s, EnvVar("COMPUTERNAME"), "<computer>");
		ReplaceWord(s, EnvVar("USERNAME"), "<user>");
		return s;
	}

	/// Settings: values that are secret or point at a person are blanked before the general sanitizing.
	static std::string SanitizeSettings(std::string_view text)
	{
		static constexpr const char* SECRET_KEYS[] = {"token", "password", "hostaddress", "code", "username"};
		std::string out;
		for (std::string_view line : StringUtil::SplitString(text, '\n', false))
		{
			const size_t eq = line.find('=');
			if (eq != std::string_view::npos)
			{
				std::string key(StringUtil::StripWhitespace(line.substr(0, eq)));
				std::transform(key.begin(), key.end(), key.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
				if (std::any_of(std::begin(SECRET_KEYS), std::end(SECRET_KEYS), [&key](const char* k) { return key.find(k) != std::string::npos; }))
				{
					out.append(line.substr(0, eq + 1));
					out.append(" <removed>\n");
					continue;
				}
			}
			out.append(line);
			out.push_back('\n');
		}
		return Sanitize(out);
	}

	/// Reads a log (also the one still being written); a long one only its start and end.
	static std::optional<std::string> ReadLog(const std::string& path)
	{
		auto fp = FileSystem::OpenManagedSharedCFile(path.c_str(), "rb", FileSystem::FileShareMode::DenyNone);
		if (!fp)
			return std::nullopt;
		const s64 size = FileSystem::FSize64(fp.get());
		if (size < 0)
			return std::nullopt;
		auto read = [&fp](s64 offset, size_t count) {
			std::string s(count, '\0');
			if (FileSystem::FSeek64(fp.get(), offset, SEEK_SET) != 0)
				return std::string();
			s.resize(std::fread(s.data(), 1, count, fp.get()));
			return s;
		};
		if (static_cast<u64>(size) <= LOG_HEAD + LOG_TAIL)
			return read(0, static_cast<size_t>(size));
		const u64 cut = static_cast<u64>(size) - LOG_HEAD - LOG_TAIL;
		return read(0, LOG_HEAD) + fmt::format("\n\n[... {} bytes left out ...]\n\n", cut) +
			   read(size - static_cast<s64>(LOG_TAIL), LOG_TAIL);
	}

	static std::vector<FILESYSTEM_FIND_DATA> Newest(const std::string& dir, const char* pattern, size_t count)
	{
		FileSystem::FindResultsArray files;
		FileSystem::FindFiles(dir.c_str(), pattern, FILESYSTEM_FIND_FILES, &files);
		std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
			return a.ModificationTime != b.ModificationTime ? a.ModificationTime > b.ModificationTime : a.FileName > b.FileName;
		});
		if (files.size() > count)
			files.resize(count);
		return std::vector<FILESYSTEM_FIND_DATA>(files.begin(), files.end());
	}

	static std::tm LocalTime(std::time_t t)
	{
		std::tm tm = {};
#ifdef _WIN32
		localtime_s(&tm, &t);
#else
		localtime_r(&t, &tm);
#endif
		return tm;
	}

	static std::string Stamp(std::time_t t, const char* format)
	{
		const std::tm tm = LocalTime(t);
		char buf[32];
		std::strftime(buf, sizeof(buf), format, &tm);
		return buf;
	}

	/// Local time zone as "+0100" (computed, strftime's %z differs between C libraries).
	static std::string ZoneOffset(std::time_t t)
	{
		const std::tm local = LocalTime(t);
		std::tm utc = {};
#ifdef _WIN32
		gmtime_s(&utc, &t);
#else
		gmtime_r(&t, &utc);
#endif
		int minutes = (local.tm_hour - utc.tm_hour) * 60 + (local.tm_min - utc.tm_min);
		const int day = (local.tm_year - utc.tm_year) * 400 + (local.tm_yday - utc.tm_yday);
		if (day > 0)
			minutes += 24 * 60;
		else if (day < 0)
			minutes -= 24 * 60;
		const int a = std::abs(minutes);
		return fmt::format("{}{:02}{:02}", minutes < 0 ? '-' : '+', a / 60, a % 60);
	}

	std::optional<Result> Create(const Options& options, Error* error)
	{
		// One moment for every time stamp in the report (zip name, system.txt, manifest, zip entry times, the
		// marker in emulog.txt), so tools/rollback/check-bugreport.py can compare them to the second.
		const std::time_t now = std::time(nullptr);
		const std::string zip_name = fmt::format("Mawarunco-bugreport-{}.zip", Stamp(now, "%Y%m%d-%H%M%S"));
		const std::string created = Stamp(now, "%Y-%m-%d %H:%M:%S");
		Console.WriteLn(fmt::format("Bug report: {}", zip_name));

		// Contents first (name in the zip, data, modification time); the buffers must live until zip_close().
		// Files read from disk keep their own modification time, generated ones get the report time.
		struct Entry
		{
			std::string name;
			std::string data;
			std::time_t mtime;
		};
		std::vector<Entry> entries;

		std::string system = fmt::format("Mawarunco {} ({})\nReport created {}\n", BuildVersion::GitRev,
			BuildVersion::GitHash, created);
		if (!options.system_info.empty())
			system += options.system_info + "\n";
		entries.push_back({"system.txt", Sanitize(system), now});
		if (!options.report_text.empty())
			entries.push_back({"report.txt", Sanitize(options.report_text), now});

		std::vector<FILESYSTEM_FIND_DATA> logs = Newest(EmuFolders::Logs, "emulog*.txt", LOGS);
		for (const FILESYSTEM_FIND_DATA& f : Newest(EmuFolders::Logs, "perf-*.txt", LOGS))
			logs.push_back(f);
		for (const FILESYSTEM_FIND_DATA& f : logs)
		{
			// With file logging off, emulog.txt is an old run's log without the marker written above.
			if (Path::GetFileName(f.FileName) == "emulog.txt" && !Log::IsFileOutputEnabled())
				continue;
			if (std::optional<std::string> text = ReadLog(f.FileName))
				entries.push_back({fmt::format("logs/{}", Path::GetFileName(f.FileName)), Sanitize(*text),
					std::min<std::time_t>(f.ModificationTime, now)});
		}

		const std::string ini = Path::Combine(EmuFolders::Settings, "PCSX2.ini");
		if (std::optional<std::string> text = ReadLog(ini))
		{
			FILESYSTEM_STAT_DATA sd;
			const std::time_t mtime = FileSystem::StatFile(ini.c_str(), &sd) ? std::min<std::time_t>(sd.ModificationTime, now) : now;
			entries.push_back({"PCSX2.ini", SanitizeSettings(*text), mtime});
		}

		if (options.include_crash_dump)
		{
			for (const char* pattern : {"crash-*.txt", "crash-*.dmp"})
			{
				for (const FILESYSTEM_FIND_DATA& f : Newest(EmuFolders::DataRoot, pattern, 1))
				{
					if (now - f.ModificationTime > DUMP_MAX_AGE)
						continue;
					if (std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(f.FileName.c_str()))
						entries.push_back({fmt::format("crash/{}", Path::GetFileName(f.FileName)),
							std::string(reinterpret_cast<const char*>(data->data()), data->size()),
							std::min<std::time_t>(f.ModificationTime, now)});
				}
			}
		}

		// Last entry: the list of all files with size and SHA-256 (tools/rollback/check-bugreport.py compares it).
		std::string manifest = fmt::format("Mawarunco bug report, format {}\nversion {}\ncreated {} {}\n", MANIFEST_FORMAT,
			BuildVersion::GitRev, created, ZoneOffset(now));
		for (const Entry& e : entries)
			manifest += fmt::format("{}  {}  {}\n", Sha256Hex(e.data), e.data.size(), e.name);
		entries.push_back({"manifest.txt", std::move(manifest), now});

		// Older reports go (they only fill the folder).
		FileSystem::FindResultsArray old;
		FileSystem::FindFiles(EmuFolders::Logs.c_str(), "Mawarunco-bugreport-*.zip", FILESYSTEM_FIND_FILES, &old);
		std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.FileName < b.FileName; });
		for (size_t i = 0; i + KEEP_REPORTS <= old.size(); i++)
			FileSystem::DeleteFilePath(old[i].FileName.c_str());

		Result result;
		result.zip_path = Path::Combine(EmuFolders::Logs, zip_name);

		int zerr = 0;
		zip_t* zf = zip_open(result.zip_path.c_str(), ZIP_CREATE | ZIP_TRUNCATE, &zerr);
		if (!zf)
		{
			Error::SetString(error, fmt::format("Cannot create {} (libzip error {}).", result.zip_path, zerr));
			return std::nullopt;
		}
		for (const Entry& e : entries)
		{
			zip_source_t* zs = zip_source_buffer(zf, e.data.data(), e.data.size(), 0);
			const zip_int64_t index = zs ? zip_file_add(zf, e.name.c_str(), zs, ZIP_FL_ENC_UTF_8 | ZIP_FL_OVERWRITE) : -1;
			if (index < 0 || zip_file_set_mtime(zf, static_cast<zip_uint64_t>(index), e.mtime, 0) != 0)
			{
				if (zs && index < 0)
					zip_source_free(zs);
				Error::SetString(error, fmt::format("Cannot add {} to the report: {}", e.name, zip_strerror(zf)));
				zip_discard(zf);
				return std::nullopt;
			}
			result.entries.push_back(e.name);
		}
		if (zip_close(zf) != 0)
		{
			Error::SetString(error, fmt::format("Cannot write the report: {}", zip_strerror(zf)));
			zip_discard(zf);
			FileSystem::DeleteFilePath(result.zip_path.c_str());
			return std::nullopt;
		}
		return result;
	}
} // namespace BugReport
