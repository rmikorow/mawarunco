// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include <QtCore/QString>

#include <functional>
#include <memory>
#include <optional>
#include <string>

class HTTPDownloader;
class QObject;
class QTimer;
class QWidget;

// Rollback fork: update check against Mawarunco's GitHub releases, and the update in place. Each release carries
// Mawarunco-Update-<tag>.7z (the files of the patch plus PCSX2's updater.exe) and its SHA-256. The archive is
// checked, the updater is taken out of it and started; it waits until Mawarunco has closed, replaces the files
// (settings, BIOS, game and own challenges are not in the archive) and starts Mawarunco again.
class LauncherUpdate
{
public:
	struct Release
	{
		QString tag;      // e.g. "v0.5.1"
		QString notes;    // release notes (Markdown)
		QString page_url; // release page on GitHub
		std::string archive_url;
		std::string checksum_url;
	};

	explicit LauncherUpdate(QObject* timer_parent);
	~LauncherUpdate();

	/// Asks GitHub for the latest release. Calls done with it if it is newer than this build and can be
	/// installed from here, otherwise with nothing (also when GitHub cannot be reached).
	void check(std::function<void(std::optional<Release>)> on_result);

	/// Downloads and checks the update, then starts the updater. True: the caller closes the program now.
	bool install(const Release& release, QWidget* parent, QString* error);

	/// Is the release tag ("v0.5.1") newer than this build's version ("v0.5.0", or "v0.5.0-3-g<commit>" for a
	/// test build of v0.5.0)?
	static bool IsNewer(const QString& tag, const QString& current);

private:
	std::string releasesUrl() const;

	std::unique_ptr<HTTPDownloader> m_http;
	QTimer* m_poll = nullptr;
};
