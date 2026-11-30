// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "LauncherUpdate.h"
#include "QtProgressCallback.h"

#include "pcsx2/BuildVersion.h"
#include "pcsx2/Config.h"
#include "pcsx2/Host.h"

#include "updater/UpdaterExtractor.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/HTTPDownloader.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include "fmt/format.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtWidgets/QApplication>

#include <array>

#ifdef _WIN32
#include "common/RedtapeWindows.h"
#include <shellapi.h>
#endif

static constexpr const char* RELEASES_URL = "https://api.github.com/repos/rmikorow/mawarunco/releases/latest";
// Downloads only from this repository's releases (GitHub redirects them to its file servers).
static constexpr const char* DOWNLOAD_PREFIX = "https://github.com/rmikorow/mawarunco/releases/download/";

static std::optional<std::array<int, 3>> ParseVersion(const QString& s)
{
	static const QRegularExpression re(QStringLiteral("^v(\\d+)\\.(\\d+)\\.(\\d+)"));
	const QRegularExpressionMatch m = re.match(s);
	if (!m.hasMatch())
		return std::nullopt;
	return std::array<int, 3>{m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()};
}

bool LauncherUpdate::IsNewer(const QString& tag, const QString& current)
{
	const std::optional<std::array<int, 3>> a = ParseVersion(tag);
	const std::optional<std::array<int, 3>> b = ParseVersion(current);
	return a.has_value() && b.has_value() && *a > *b;
}

LauncherUpdate::LauncherUpdate(QObject* timer_parent)
{
	// No OS details in the user agent, only the program and its version (GitHub requires one).
	m_http = HTTPDownloader::Create(fmt::format("Mawarunco/{}", BuildVersion::GitRev));
	if (m_http)
		m_http->SetTimeout(120.0f);
	m_poll = new QTimer(timer_parent);
	m_poll->setInterval(50);
	QObject::connect(m_poll, &QTimer::timeout, m_poll, [this]() {
		m_http->PollRequests();
		if (!m_http->HasAnyRequests())
			m_poll->stop();
	});
}

LauncherUpdate::~LauncherUpdate() = default;

std::string LauncherUpdate::releasesUrl() const
{
	// Tests: [Launcher] UpdateUrl may point to a server on this PC.
	const std::string url = Host::GetBaseStringSettingValue("Launcher", "UpdateUrl", RELEASES_URL);
	if (url.starts_with("http://127.0.0.1:") || url.starts_with("http://localhost:"))
		return url;
	return RELEASES_URL;
}

void LauncherUpdate::check(std::function<void(std::optional<Release>)> on_result)
{
	if (!m_http)
	{
		on_result(std::nullopt);
		return;
	}
	// The answer is handed on only after PollRequests() has returned: the caller may open a dialog, whose event
	// loop runs the poll timer again, and a nested PollRequests() corrupts the downloader's request list.
	auto done = [on_result = std::move(on_result), timer = m_poll](std::optional<Release> release) {
		QTimer::singleShot(0, timer, [on_result, release = std::move(release)]() { on_result(release); });
	};
	const bool test_server = releasesUrl() != RELEASES_URL;
	m_http->CreateRequest(releasesUrl(), [done = std::move(done), test_server](s32 status, const std::string&, HTTPDownloader::Request::Data data) {
		if (status != HTTPDownloader::HTTP_STATUS_OK)
		{
			Console.Warning(fmt::format("Update check: no answer from GitHub ({})", status));
			done(std::nullopt);
			return;
		}
		const QJsonObject obj = QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char*>(data.data()),
			static_cast<qsizetype>(std::min<size_t>(data.size(), 4 * 1024 * 1024)))).object();
		Release r;
		r.tag = obj.value(QStringLiteral("tag_name")).toString();
		r.notes = obj.value(QStringLiteral("body")).toString().left(20000);
		r.page_url = obj.value(QStringLiteral("html_url")).toString();
		if (!LauncherUpdate::IsNewer(r.tag, QString::fromUtf8(BuildVersion::GitRev)))
		{
			Console.WriteLn(fmt::format("Update check: up to date ({} is the latest release)", r.tag.toStdString()));
			done(std::nullopt);
			return;
		}
		const QString archive = QStringLiteral("Mawarunco-Update-%1.7z").arg(r.tag);
		for (const QJsonValue& v : obj.value(QStringLiteral("assets")).toArray())
		{
			const QJsonObject asset = v.toObject();
			const QString name = asset.value(QStringLiteral("name")).toString();
			const std::string url = asset.value(QStringLiteral("browser_download_url")).toString().toStdString();
			if (!url.starts_with(DOWNLOAD_PREFIX) && !(test_server && url.starts_with("http://127.0.0.1:")))
				continue;
			if (name == archive)
				r.archive_url = url;
			else if (name == archive + QStringLiteral(".sha256.txt"))
				r.checksum_url = url;
		}
		if (!r.page_url.startsWith(QStringLiteral("https://github.com/rmikorow/mawarunco/")))
			r.page_url = QStringLiteral("https://github.com/rmikorow/mawarunco/releases/latest");
		Console.WriteLn(fmt::format("Update check: {} is available{}", r.tag.toStdString(),
			(r.archive_url.empty() || r.checksum_url.empty()) ? " (no update archive: download it from the release page)" : ""));
		done(std::move(r));
	});
	if (!m_poll->isActive())
		m_poll->start();
}

bool LauncherUpdate::install(const Release& release, QWidget* parent, QString* error)
{
#ifdef _WIN32
	if (!m_http || release.archive_url.empty() || release.checksum_url.empty())
	{
		*error = QCoreApplication::translate("LauncherUpdate", "This release has no update archive.");
		return false;
	}
	const std::string& app_dir = EmuFolders::AppRoot;
	const std::string archive_path = Path::Combine(app_dir, UPDATER_ARCHIVE_NAME);
	const std::string updater_path = Path::Combine(app_dir, UPDATER_EXECUTABLE);

	// The updater writes into the program folder: it must be writable (no admin rights are asked for).
	{
		const std::string probe = Path::Combine(app_dir, "update-write-test.txt");
		if (!FileSystem::WriteStringToFile(probe.c_str(), "test"))
		{
			*error = QCoreApplication::translate("LauncherUpdate", "The program folder is not writable. Use the setup instead.");
			return false;
		}
		FileSystem::DeleteFilePath(probe.c_str());
	}

	QtModalProgressCallback progress(parent);
	progress.SetTitle("Mawarunco");
	progress.SetCancellable(true);

	// Blocking downloads (the poll timer must not run meanwhile, the progress dialog keeps the window alive).
	m_poll->stop();
	auto fetch = [this, &progress](const std::string& url, bool show_progress, s32* status) {
		std::optional<std::vector<u8>> result;
		m_http->CreateRequest(url, [&result, status](s32 code, const std::string&, HTTPDownloader::Request::Data data) {
			*status = code;
			if (code == HTTPDownloader::HTTP_STATUS_OK && !data.empty())
				result = std::move(data);
		}, show_progress ? &progress : nullptr);
		while (m_http->HasAnyRequests())
		{
			QApplication::processEvents(QEventLoop::AllEvents, 30);
			m_http->PollRequests();
		}
		return result;
	};

	progress.SetStatusText(QCoreApplication::translate("LauncherUpdate", "Downloading Mawarunco %1 ...").arg(release.tag).toUtf8().constData());
	s32 status = 0;
	const std::optional<std::vector<u8>> checksum_file = fetch(release.checksum_url, false, &status);
	if (!checksum_file.has_value())
	{
		*error = QCoreApplication::translate("LauncherUpdate", "Download failed (%1).").arg(status);
		return false;
	}
	static const QRegularExpression hex(QStringLiteral("^([0-9A-Fa-f]{64})"));
	const QRegularExpressionMatch expected = hex.match(QString::fromLatin1(
		reinterpret_cast<const char*>(checksum_file->data()), static_cast<qsizetype>(std::min<size_t>(checksum_file->size(), 1024))));
	if (!expected.hasMatch())
	{
		*error = QCoreApplication::translate("LauncherUpdate", "The checksum file of the update is not readable.");
		return false;
	}
	const std::optional<std::vector<u8>> archive = fetch(release.archive_url, true, &status);
	if (!archive.has_value())
	{
		*error = (status == HTTPDownloader::HTTP_STATUS_CANCELLED) ?
		             QCoreApplication::translate("LauncherUpdate", "Download cancelled.") :
		             QCoreApplication::translate("LauncherUpdate", "Download failed (%1).").arg(status);
		return false;
	}
	const QByteArray actual = QCryptographicHash::hash(QByteArrayView(archive->data(), static_cast<qsizetype>(archive->size())),
		QCryptographicHash::Sha256).toHex();
	if (QString::fromLatin1(actual).compare(expected.captured(1), Qt::CaseInsensitive) != 0)
	{
		*error = QCoreApplication::translate("LauncherUpdate", "The download is damaged (checksum does not match). Nothing was changed.");
		return false;
	}
	Console.WriteLn(fmt::format("Update: {} downloaded, SHA-256 {} matches", release.tag.toStdString(), actual.toStdString()));

	if (FileSystem::FileExists(archive_path.c_str()) && !FileSystem::DeleteFilePath(archive_path.c_str()))
	{
		*error = QCoreApplication::translate("LauncherUpdate", "Could not remove an old update.7z in the program folder.");
		return false;
	}
	if (!FileSystem::WriteBinaryFile(archive_path.c_str(), archive->data(), archive->size()))
	{
		*error = QCoreApplication::translate("LauncherUpdate", "Could not write update.7z into the program folder.");
		return false;
	}
	std::string extract_error;
	if (!ExtractUpdater(archive_path.c_str(), updater_path.c_str(), &extract_error))
	{
		FileSystem::DeleteFilePath(archive_path.c_str());
		*error = QCoreApplication::translate("LauncherUpdate", "Could not unpack the updater: %1").arg(QString::fromStdString(extract_error));
		return false;
	}

	// The updater waits until this process has ended, installs and starts Mawarunco again.
	const std::string program_path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdString();
	const std::wstring wupdater = StringUtil::UTF8StringToWideString(updater_path);
	const std::wstring wdir = StringUtil::UTF8StringToWideString(app_dir);
	const std::wstring arguments = StringUtil::UTF8StringToWideString(fmt::format("{} \"{}\" \"{}\" \"{}\"",
		QCoreApplication::applicationPid(), app_dir, archive_path, program_path));
	SHELLEXECUTEINFOW sei = {};
	sei.cbSize = sizeof(sei);
	sei.lpFile = wupdater.c_str();
	sei.lpParameters = arguments.c_str();
	sei.lpDirectory = wdir.c_str();
	sei.nShow = SW_SHOWNORMAL;
	if (!ShellExecuteExW(&sei))
	{
		*error = QCoreApplication::translate("LauncherUpdate", "Could not start the updater: %1")
		             .arg(QString::fromStdString(Error::CreateWin32(GetLastError()).GetDescription()));
		return false;
	}
	Console.WriteLn("Update: updater started, Mawarunco closes");
	return true;
#else
	*error = QCoreApplication::translate("LauncherUpdate", "Updates from the start window need Windows.");
	return false;
#endif
}
