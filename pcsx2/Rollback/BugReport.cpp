// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Rollback/BugReport.h"

#include "BuildVersion.h"
#include "Config.h"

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

	static std::string Stamp(const char* format)
	{
		const std::time_t now = std::time(nullptr);
		std::tm tm = {};
#ifdef _WIN32
		localtime_s(&tm, &now);
#else
		localtime_r(&now, &tm);
#endif
		char buf[32];
		std::strftime(buf, sizeof(buf), format, &tm);
		return buf;
	}

	std::optional<Result> Create(const Options& options, Error* error)
	{
		// Contents first (name in the zip, data); the buffers must live until zip_close().
		std::vector<std::pair<std::string, std::string>> entries;

		std::string system = fmt::format("Mawarunco {} ({})\nReport created {}\n", BuildVersion::GitRev,
			BuildVersion::GitHash, Stamp("%Y-%m-%d %H:%M"));
		if (!options.system_info.empty())
			system += options.system_info + "\n";
		entries.emplace_back("system.txt", Sanitize(system));

		std::vector<FILESYSTEM_FIND_DATA> logs = Newest(EmuFolders::Logs, "emulog*.txt", LOGS);
		for (const FILESYSTEM_FIND_DATA& f : Newest(EmuFolders::Logs, "perf-*.txt", LOGS))
			logs.push_back(f);
		for (const FILESYSTEM_FIND_DATA& f : logs)
		{
			if (std::optional<std::string> text = ReadLog(f.FileName))
				entries.emplace_back(fmt::format("logs/{}", Path::GetFileName(f.FileName)), Sanitize(*text));
		}

		const std::string ini = Path::Combine(EmuFolders::Settings, "PCSX2.ini");
		if (std::optional<std::string> text = ReadLog(ini))
			entries.emplace_back("PCSX2.ini", SanitizeSettings(*text));

		if (options.include_crash_dump)
		{
			const std::time_t now = std::time(nullptr);
			for (const char* pattern : {"crash-*.txt", "crash-*.dmp"})
			{
				for (const FILESYSTEM_FIND_DATA& f : Newest(EmuFolders::DataRoot, pattern, 1))
				{
					if (now - f.ModificationTime > DUMP_MAX_AGE)
						continue;
					if (std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(f.FileName.c_str()))
						entries.emplace_back(fmt::format("crash/{}", Path::GetFileName(f.FileName)),
							std::string(reinterpret_cast<const char*>(data->data()), data->size()));
				}
			}
		}

		// Older reports go (they only fill the folder).
		FileSystem::FindResultsArray old;
		FileSystem::FindFiles(EmuFolders::Logs.c_str(), "Mawarunco-bugreport-*.zip", FILESYSTEM_FIND_FILES, &old);
		std::sort(old.begin(), old.end(), [](const auto& a, const auto& b) { return a.FileName < b.FileName; });
		for (size_t i = 0; i + KEEP_REPORTS <= old.size(); i++)
			FileSystem::DeleteFilePath(old[i].FileName.c_str());

		Result result;
		result.zip_path = Path::Combine(EmuFolders::Logs, fmt::format("Mawarunco-bugreport-{}.zip", Stamp("%Y%m%d-%H%M%S")));

		int zerr = 0;
		zip_t* zf = zip_open(result.zip_path.c_str(), ZIP_CREATE | ZIP_TRUNCATE, &zerr);
		if (!zf)
		{
			Error::SetString(error, fmt::format("Cannot create {} (libzip error {}).", result.zip_path, zerr));
			return std::nullopt;
		}
		for (const auto& [name, data] : entries)
		{
			zip_source_t* zs = zip_source_buffer(zf, data.data(), data.size(), 0);
			if (!zs || zip_file_add(zf, name.c_str(), zs, ZIP_FL_ENC_UTF_8 | ZIP_FL_OVERWRITE) < 0)
			{
				if (zs)
					zip_source_free(zs);
				Error::SetString(error, fmt::format("Cannot add {} to the report: {}", name, zip_strerror(zf)));
				zip_discard(zf);
				return std::nullopt;
			}
			result.entries.push_back(name);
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
