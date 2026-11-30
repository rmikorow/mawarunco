// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Error;

/// Bug reports: packs the player's description, the recent logs, the settings and system information into one
/// zip in the logs folder, which the player hands to the developer (nothing is sent by the program). IP
/// addresses, the Windows user folder, the user and computer name, the last host address and secrets in the
/// settings are removed before anything is packed. manifest.txt lists every file with size and SHA-256;
/// tools/rollback/check-bugreport.py checks a received zip against a fixed list of allowed files.
namespace BugReport
{
	struct Options
	{
		/// Extra lines for system.txt (the frontend adds what it knows: OS, screen, ...).
		std::string system_info;
		/// The player's description (report.txt), cleaned like the logs.
		std::string report_text;
		/// Also pack the newest crash dump (program memory at the moment of a crash), if one is recent.
		bool include_crash_dump = true;
	};

	struct Result
	{
		std::string zip_path;
		std::vector<std::string> entries; ///< names inside the zip
	};

	std::optional<Result> Create(const Options& options, Error* error);

	/// Removes addresses, user paths and names from log text (exposed for tests).
	std::string Sanitize(std::string_view text);
} // namespace BugReport
