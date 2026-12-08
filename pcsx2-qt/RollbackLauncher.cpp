// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "RollbackLauncher.h"
#include "ChallengeEditor.h"
#include "LobbyClient.h"
#include "MainWindow.h"
#include "QtHost.h"

#include "pcsx2/BuildVersion.h"
#include "pcsx2/Config.h"
#include "pcsx2/Host.h"
#include "pcsx2/Rollback/BootShortcut.h"
#include "pcsx2/Rollback/Challenges.h"
#include "pcsx2/Rollback/BugReport.h"
#include "pcsx2/Rollback/FucButtons.h"
#include "pcsx2/Rollback/FucNames.h"
#include "pcsx2/Rollback/Netplay.h"
#include "pcsx2/VMManager.h"
#include "pcsx2/ps2/BiosTools.h"
#include "pcsx2/Input/InputManager.h"

#include "IconsFontAwesome.h"
#include "IconsPromptFont.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/MD5Digest.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include "fmt/format.h"

#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QSysInfo>
#include <QtCore/QPropertyAnimation>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QLocale>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QCloseEvent>
#include <QtGui/QDesktopServices>
#include <QtGui/QFontDatabase>
#include <QtGui/QHideEvent>
#include <QtGui/QShowEvent>
#include <QtGui/QRegularExpressionValidator>
#include <QtGui/QKeyEvent>
#include <QtGui/QScreen>
#include <QtCore/QSignalBlocker>
#include <QtWidgets/QApplication>
#include <QtWidgets/QButtonGroup>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFrame>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QInputDialog>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QVBoxLayout>

#include <array>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

static constexpr const char* SECTION = "Launcher";
static constexpr int DEFAULT_PORT = 7000;
static constexpr int DEFAULT_DELAY = 1;
static constexpr int DEFAULT_ROLLBACK = 2;
static constexpr int MAX_DELAY = 3;
static constexpr int MAX_ROLLBACK = 8;
// Room list item data (column 0): Qt::UserRole = lobby id, + 1 = needs a code, and these two.
static constexpr int ROLE_IS_MATCH = Qt::UserRole + 2;   // running match (spectate) instead of an open room (play)
static constexpr int ROLE_SPECTATORS = Qt::UserRole + 3; // spectators of a running match
static constexpr s64 BIOS_SIZE = 4 * 1024 * 1024;
// The one BIOS Mawarunco runs with: Japan v01.00 (SCPH-10000). Rollback needs both players to compute the same
// game bit for bit, and another BIOS version boots into different memory and timing, so every other BIOS is
// refused (identified by the MD5 of the file; only the hash is here, never the BIOS).
static constexpr const char* REQUIRED_BIOS_MD5 = "ACF4730CEB38AC9D8C7D8E21F2614600";
static constexpr const char* REQUIRED_BIOS_TEXT = "Japan v1.00 (SCPH-10000)";

/// MD5 of a file as upper case hex, empty if it cannot be read.
static std::string FileMD5(const std::string& path)
{
	const std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(path.c_str());
	if (!data.has_value())
		return {};
	MD5Digest md5;
	md5.Update(data->data(), static_cast<u32>(data->size()));
	u8 digest[16] = {};
	md5.Final(digest);
	std::string hex;
	for (const u8 b : digest)
		hex += fmt::format("{:02X}", b);
	return hex;
}

static bool IsRequiredBios(const std::string& path)
{
	return FileSystem::GetPathFileSize(path.c_str()) == BIOS_SIZE &&
		   StringUtil::Strcasecmp(FileMD5(path).c_str(), REQUIRED_BIOS_MD5) == 0;
}

// Common 4:3 resolutions for the display page (the game is 4:3).
static constexpr std::array<std::pair<int, int>, 12> RESOLUTIONS = {{{640, 480}, {800, 600}, {960, 720}, {1024, 768},
	{1280, 960}, {1400, 1050}, {1440, 1080}, {1600, 1200}, {1920, 1440}, {2048, 1536}, {2560, 1920}, {2880, 2160}}};
static constexpr int DEFAULT_RESOLUTION = 4; // 1280x960

/// Internal resolution multiplier that renders at least as many lines as the chosen height (PS2: 480).
static int UpscaleForHeight(int height)
{
	return std::max(1, (height + 479) / 480);
}

/// Name field of the player profile (settings page and first-start dialog): the game's font has upper-case
/// letters, digits and a few signs only.
static void SetupNameEdit(QLineEdit* edit)
{
	edit->setMaxLength(static_cast<int>(FucNames::MAX_LENGTH));
	edit->setPlaceholderText(QObject::tr("YOUR NAME"));
	edit->setToolTip(QObject::tr("Shown above your health bar and in the room list"));
	edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[A-Za-z0-9 .!?-]*")), edit));
	QObject::connect(edit, &QLineEdit::textEdited, edit, [edit](const QString& text) {
		const int cursor = edit->cursorPosition();
		edit->setText(text.toUpper());
		edit->setCursorPosition(cursor);
	});
}

/// Country box of the player profile: all ISO countries by name, "(not shown)" first, `wanted` selected.
static void FillCountries(QComboBox* box, const QString& wanted)
{
	std::vector<std::pair<QString, QString>> countries; // name, code
	for (int t = 1; t <= static_cast<int>(QLocale::LastTerritory); t++)
	{
		const QLocale::Territory territory = static_cast<QLocale::Territory>(t);
		const QString code = QLocale::territoryToCode(territory);
		if (code.size() == 2 && code.at(0).isUpper() && code.at(1).isUpper())
			countries.emplace_back(QLocale::territoryToString(territory), code);
	}
	std::sort(countries.begin(), countries.end());
	countries.erase(std::unique(countries.begin(), countries.end(),
						[](const auto& a, const auto& b) { return a.second == b.second; }),
		countries.end());
	box->setToolTip(QObject::tr("Shown next to your name in the room list"));
	box->addItem(QObject::tr("(not shown)"), QString());
	for (const auto& [name, code] : countries)
		box->addItem(QStringLiteral("%1  (%2)").arg(name, code), code);
	box->setCurrentIndex(std::max(box->findData(wanted), 0));
}

/// The saved country; "auto" (never chosen) is the system region (no IP lookup).
static QString SavedCountry()
{
	const std::string saved = Host::GetBaseStringSettingValue("Launcher", "Country", "auto");
	return (saved == "auto") ? QLocale::territoryToCode(QLocale::system().territory()) : QString::fromStdString(saved);
}

bool RollbackLauncher::IsEnabled()
{
	return Host::GetBaseBoolSettingValue("UI", "RollbackLauncher", false);
}

// Look of the start window: dark, crimson and gold, large menu entries like a game menu. Applies to this
// window only (the PCSX2 windows keep their theme). No artwork from the game is used.
static const char* LAUNCHER_STYLE = R"(
#RollbackLauncher {
	background: qlineargradient(x1:0, y1:0, x2:1, y2:1, stop:0 #0d0a10, stop:0.55 #1a0c14, stop:1 #330d18);
}
#RollbackLauncher QLabel { color: #e9e2d6; background: transparent; }
QLabel#Title { color: #f3e7c4; font-size: 26px; font-weight: 800; letter-spacing: 3px; }
QLabel#Subtitle { color: #c8a24a; font-size: 12px; font-weight: 600; letter-spacing: 6px; }
QLabel#Version { color: #8a8178; font-size: 11px; font-weight: 600; letter-spacing: 1px; }
QPushButton#Update {
	color: #1a0c14; background: #e0c27a; border: none; border-radius: 3px;
	padding: 3px 10px; font-size: 11px; font-weight: 700; letter-spacing: 1px;
}
QPushButton#Update:hover { background: #f0d48c; }
QDialog#BugReport { background: #1a0c14; }
QPlainTextEdit {
	color: #f3e7c4; background: rgba(0, 0, 0, 120); border: 1px solid rgba(200, 162, 74, 90);
	border-radius: 3px; padding: 4px; font-size: 13px; selection-background-color: #c8102e;
}
QPlainTextEdit:focus { border-color: #e0c27a; }
QLabel#PageTitle { color: #f3e7c4; font-size: 18px; font-weight: 700; letter-spacing: 2px; }
QLabel#Hint { color: #a99f93; font-size: 12px; }
QLabel#Status { color: #cfc6b8; font-size: 12px; }
QLabel#Section { color: #c8a24a; font-size: 13px; font-weight: 800; letter-spacing: 3px; padding-top: 4px; }
QLabel#Counter { color: #cfc6b8; font-size: 12px; font-weight: 600; }
QCheckBox { color: #e9e2d6; font-size: 13px; spacing: 8px; }
QScrollArea#PageScroll { background: transparent; border: none; }
QScrollArea#PageScroll > QWidget > QWidget { background: transparent; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: rgba(200, 162, 74, 90); border-radius: 4px; min-height: 30px; }
QScrollBar::handle:vertical:hover { background: rgba(200, 162, 74, 160); }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }
QFrame#ThickRule { background: rgba(200, 162, 74, 150); max-height: 3px; min-height: 3px; border: none; }
QFrame#ThinRule { background: rgba(200, 162, 74, 60); max-height: 1px; min-height: 1px; border: none; }
QFrame#Rule { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #c8a24a, stop:1 transparent); max-height: 1px; min-height: 1px; border: none; }
QFrame#Panel { background: rgba(10, 6, 10, 150); border: 1px solid rgba(200, 162, 74, 60); border-radius: 6px; }

QPushButton#MenuEntry {
	color: #d8cfc2; background: transparent; border: none; border-left: 3px solid transparent;
	text-align: left; padding: 10px 18px; font-size: 17px; font-weight: 700; letter-spacing: 2px;
}
QPushButton#MenuEntry:hover { color: #ffffff; background: rgba(200, 16, 46, 60); }
QPushButton#MenuEntry:checked { color: #ffffff; border-left: 3px solid #c8a24a;
	background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 rgba(200, 16, 46, 170), stop:1 rgba(200, 16, 46, 0)); }

QPushButton#Action {
	color: #ffffff; font-size: 15px; font-weight: 700; letter-spacing: 1px; padding: 10px 18px;
	border: 1px solid #e0b85a; border-radius: 4px;
	background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #d3203f, stop:1 #8e0c22);
}
QPushButton#Action:hover { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #e83353, stop:1 #a8102a); }
QPushButton#Action:pressed { background: #7a0a1d; }
QPushButton#Action:disabled { color: #8a7f76; border-color: #5a4a3a; background: #2a1c20; }

QPushButton#Tab, QPushButton#Delay {
	color: #cfc6b8; background: rgba(255, 255, 255, 12); border: 1px solid rgba(200, 162, 74, 70);
	padding: 6px 14px; font-size: 13px; font-weight: 600;
}
QPushButton#Tab:checked, QPushButton#Delay:checked { color: #1a0c14; background: #c8a24a; border-color: #e0c27a; }
QPushButton#Tab:disabled { color: #6f665e; border-color: rgba(200, 162, 74, 30); }
QPushButton#Tab:hover:!checked, QPushButton#Delay:hover:!checked { background: rgba(200, 162, 74, 50); }

QLineEdit {
	color: #f3e7c4; background: rgba(0, 0, 0, 120); border: 1px solid rgba(200, 162, 74, 90);
	border-radius: 3px; padding: 8px; font-size: 14px; selection-background-color: #c8102e;
}
QLineEdit:focus { border-color: #e0c27a; }
QPushButton#BindRow, QPushButton#BindRowPractice {
	background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 rgba(70, 40, 120, 150), stop:1 rgba(30, 20, 60, 110));
	border: 1px solid rgba(200, 162, 74, 40); border-radius: 3px;
}
QPushButton#BindRowPractice {
	background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 rgba(120, 80, 30, 150), stop:1 rgba(60, 35, 20, 110));
}
QPushButton#BindRow:hover, QPushButton#BindRowPractice:hover { border-color: #e0c27a; }
QPushButton#BindRow:checked, QPushButton#BindRowPractice:checked {
	background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #8a3cf0, stop:1 #3a2a9a); border-color: #ffffff;
}
QLabel#BindName { color: #f3e7c4; font-size: 13px; font-weight: 700; letter-spacing: 1px; }
QLabel#BindGlyph { color: #ffffff; }
QComboBox {
	color: #f3e7c4; background: rgba(0, 0, 0, 120); border: 1px solid rgba(200, 162, 74, 90);
	border-radius: 3px; padding: 5px 8px; font-size: 13px;
}
QComboBox:hover { border-color: #e0c27a; }
QComboBox QAbstractItemView { color: #e9e2d6; background: #1a0c14; selection-background-color: #c8102e; }
QTreeWidget {
	color: #e9e2d6; background: rgba(0, 0, 0, 110); border: 1px solid rgba(200, 162, 74, 70);
	border-radius: 3px; font-size: 13px; alternate-background-color: rgba(255, 255, 255, 8);
}
QTreeWidget::item { padding: 5px 4px; }
QTreeWidget::item:selected { color: #ffffff; background: rgba(200, 16, 46, 170); }
QHeaderView::section {
	color: #c8a24a; background: rgba(0, 0, 0, 140); border: none; border-bottom: 1px solid rgba(200, 162, 74, 70);
	padding: 5px 6px; font-size: 12px; font-weight: 700; letter-spacing: 1px;
}
)";

RollbackLauncher::RollbackLauncher()
{
	// All texts go through tr() (context "RollbackLauncher"), so translations can be added later.
	setObjectName(QStringLiteral("RollbackLauncher"));
	setAttribute(Qt::WA_StyledBackground, true);
	setStyleSheet(QString::fromUtf8(LAUNCHER_STYLE));
	setWindowTitle(QStringLiteral("Mawarunco"));
	setWindowIcon(QtHost::GetAppIcon());
	setMinimumSize(900, 600);

	importInstallerChoices();

	// Hotkeys added after a player's settings were written (updates keep the settings file).
	if (!Host::ContainsBaseSettingValue("Hotkeys", "ChallengeMoveLog"))
	{
		Host::SetBaseStringSettingValue("Hotkeys", "ChallengeMoveLog", "Keyboard/F7");
		Host::CommitBaseSettingChanges();
	}

	// The local player's in-game button layout (kept here, the game cannot save it with memory cards off).
	if (const std::optional<FucButtons::Layout> layout =
			FucButtons::FromString(Host::GetBaseStringSettingValue(SECTION, "ButtonLayout", "")))
	{
		FucButtons::SetLocal(*layout);
	}

	QVBoxLayout* root = new QVBoxLayout(this);
	root->setContentsMargins(28, 22, 28, 16);
	root->setSpacing(10);

	// ---- Header ---------------------------------------------------------------------------------------------
	QLabel* title = new QLabel(QStringLiteral("FATE / UNLIMITED CODES"), this);
	title->setObjectName(QStringLiteral("Title"));
	QLabel* subtitle = new QLabel(tr("MAWARUNCO  -  ROLLBACK NETPLAY"), this);
	subtitle->setObjectName(QStringLiteral("Subtitle"));
	root->addWidget(title);
	// The program version at the right end of the subtitle row (players compare it: rooms of other versions
	// are not listed). A release shows its tag, e.g. "v0.4.2"; a test build "v0.4.2-3-g<commit>".
	QLabel* version = new QLabel(QString::fromUtf8(BuildVersion::GitRev), this);
	version->setObjectName(QStringLiteral("Version"));
	version->setToolTip(tr("Mawarunco %1 (%2)").arg(QString::fromUtf8(BuildVersion::GitRev),
		QString::fromUtf8(BuildVersion::GitHash).left(9)));
	version->setTextInteractionFlags(Qt::TextSelectableByMouse);
	QHBoxLayout* subtitle_row = new QHBoxLayout();
	subtitle_row->addWidget(subtitle);
	subtitle_row->addStretch(1);
	// Shown when the update check finds a newer release.
	m_update_button = new QPushButton(this);
	m_update_button->setObjectName(QStringLiteral("Update"));
	m_update_button->setCursor(Qt::PointingHandCursor);
	m_update_button->hide();
	connect(m_update_button, &QPushButton::clicked, this, &RollbackLauncher::onUpdateClicked);
	subtitle_row->addWidget(m_update_button, 0, Qt::AlignBottom);
	subtitle_row->addSpacing(10);
	subtitle_row->addWidget(version, 0, Qt::AlignBottom);
	root->addLayout(subtitle_row);
	QFrame* rule = new QFrame(this);
	rule->setObjectName(QStringLiteral("Rule"));
	root->addWidget(rule);

	// ---- Menu (left) and pages (right) ----------------------------------------------------------------------
	QHBoxLayout* body = new QHBoxLayout();
	body->setSpacing(24);
	root->addLayout(body, 1);

	QVBoxLayout* menu = new QVBoxLayout();
	menu->setSpacing(4);
	menu->setContentsMargins(0, 12, 0, 0);
	body->addLayout(menu);

	m_pages = new QStackedWidget(this);
	body->addWidget(m_pages, 1);

	QButtonGroup* menu_group = new QButtonGroup(this);
	auto add_menu_entry = [this, menu, menu_group](const QString& text, QWidget* page) {
		QPushButton* b = new QPushButton(text, this);
		b->setObjectName(QStringLiteral("MenuEntry"));
		b->setCheckable(true);
		b->setCursor(Qt::PointingHandCursor);
		b->setMinimumWidth(230);
		menu_group->addButton(b);
		menu->addWidget(b);
		if (page)
		{
			const int index = m_pages->addWidget(page);
			connect(b, &QPushButton::clicked, this, [this, index]() { m_pages->setCurrentIndex(index); });
		}
		return b;
	};

	// Helper for the pages: a panel with a title, a description and content below.
	auto make_page = [this](const QString& page_title, const QString& description, QVBoxLayout** content) {
		QFrame* page = new QFrame(this);
		page->setObjectName(QStringLiteral("Panel"));
		QVBoxLayout* l = new QVBoxLayout(page);
		l->setContentsMargins(22, 18, 22, 18);
		l->setSpacing(12);
		QLabel* t = new QLabel(page_title, page);
		t->setObjectName(QStringLiteral("PageTitle"));
		l->addWidget(t);
		if (!description.isEmpty())
		{
			QLabel* d = new QLabel(description, page);
			d->setObjectName(QStringLiteral("Hint"));
			d->setWordWrap(true);
			l->addWidget(d);
		}
		*content = l;
		return page;
	};
	auto make_action = [this](const QString& text) {
		QPushButton* b = new QPushButton(text, this);
		b->setObjectName(QStringLiteral("Action"));
		b->setCursor(Qt::PointingHandCursor);
		return b;
	};

	// ---- Page: online ------------------------------------------------------------------------------------
	// Top: one list of open rooms (to play) and running matches (to spectate); double-click plays or spectates.
	// Below: JOIN / SPECTATE for the selected entry, and on the right the host's delay and rollback with HOST for
	// an own room. Bottom: the direct connection by IP address. Name and country are on the settings page.
	QVBoxLayout* online = nullptr;
	QFrame* online_page = make_page(tr("ONLINE  -  VS. 2P"), QString(), &online);
	QScrollArea* online_scroll = new QScrollArea(this);
	online_scroll->setObjectName(QStringLiteral("PageScroll"));
	online_scroll->setWidgetResizable(true);
	online_scroll->setFrameShape(QFrame::NoFrame);
	online_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	online_scroll->setWidget(online_page);
	m_online_page = online_scroll;
	const int port = Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT);

	auto make_section = [online_page](const QString& text) {
		QLabel* l = new QLabel(text, online_page);
		l->setObjectName(QStringLiteral("Section"));
		return l;
	};
	auto make_rule = [online_page](bool thick) {
		QFrame* f = new QFrame(online_page);
		f->setObjectName(thick ? QStringLiteral("ThickRule") : QStringLiteral("ThinRule"));
		return f;
	};

	// ---- Rooms and matches: one list (name and country of the player are on the settings page) ----
	m_room_list = new QTreeWidget(online_page);
	m_room_list->setHeaderLabels({tr("HOST"), tr("COUNTRY"), tr("DELAY"), tr("ROLLBACK"), tr("PLAYERS"), tr("SPECTATORS")});
	m_room_list->setRootIsDecorated(false);
	m_room_list->setUniformRowHeights(true);
	m_room_list->setAlternatingRowColors(true);
	m_room_list->setSelectionMode(QAbstractItemView::SingleSelection);
	m_room_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_room_list->header()->setStretchLastSection(false);
	m_room_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	for (int column = 1; column < 6; column++)
		m_room_list->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
	m_room_list->setMinimumHeight(130);
	m_room_list->setToolTip(tr("Double-click an open room to play, a running match to spectate"));
	online->addWidget(m_room_list, 1);
	QHBoxLayout* rooms_status_row = new QHBoxLayout();
	m_rooms_status = new QLabel(online_page);
	m_rooms_status->setObjectName(QStringLiteral("Hint"));
	m_rooms_status->setTextFormat(Qt::PlainText);
	rooms_status_row->addWidget(m_rooms_status, 1);
	m_online_count = new QLabel(online_page);
	m_online_count->setObjectName(QStringLiteral("Counter"));
	m_online_count->setToolTip(tr("Players with Mawarunco open on the room list, waiting in a room or in a match"));
	rooms_status_row->addWidget(m_online_count);
	rooms_status_row->addSpacing(12);
	QPushButton* rooms_refresh = new QPushButton(tr("Refresh"), online_page);
	rooms_refresh->setObjectName(QStringLiteral("Tab"));
	rooms_status_row->addWidget(rooms_refresh);
	online->addLayout(rooms_status_row);
	online->addWidget(make_rule(true));

	// ---- Play, spectate, host ----
	QHBoxLayout* actions = new QHBoxLayout();
	actions->setSpacing(10);
	m_join_room_button = make_action(tr("JOIN"));
	m_join_room_button->setToolTip(tr("Join the selected room as player 2.\nBoth players boot their own copy of the game to "
									  "the character select, all characters unlocked, each with their own button config."));
	m_join_room_button->setEnabled(false);
	actions->addWidget(m_join_room_button);
	m_watch_button = make_action(tr("SPECTATE"));
	m_watch_button->setToolTip(tr("Watch the selected match. Up to 4 spectators per match; a match that already runs "
								  "is caught up first, then you watch live."));
	m_watch_button->setEnabled(false);
	actions->addWidget(m_watch_button);
	actions->addStretch(1);
	m_create_room_button = make_action(tr("HOST"));
	m_create_room_button->setToolTip(tr("Open a room as player 1 with the delay and rollback next to it.\n"
										"The room list shows your name, country and settings, never your IP address; the "
										"player who joins gets it to connect to you.\n"
										"Rooms usually work without port forwarding; if the other player cannot connect, "
										"forward UDP port %1 in your router.")
										 .arg(port));
	// The host decides delay and rollback for both players (also for HOST in the direct connection).
	QLabel* delay_label = new QLabel(tr("Delay"), online_page);
	delay_label->setToolTip(tr("Input delay in frames for both players. 1 is recommended."));
	actions->addWidget(delay_label);
	m_delay_box = new QComboBox(online_page);
	m_delay_box->setToolTip(delay_label->toolTip());
	for (int i = 0; i <= MAX_DELAY; i++)
		m_delay_box->addItem(QString::number(i), i);
	m_delay_box->setCurrentIndex(m_delay_box->findData(std::clamp(Host::GetBaseIntSettingValue(SECTION, "Delay", DEFAULT_DELAY), 0, MAX_DELAY)));
	actions->addWidget(m_delay_box);
	QLabel* rollback_label = new QLabel(tr("Rollback"), online_page);
	rollback_label->setToolTip(tr("How many frames the game may predict before it waits for the other player. "
								  "More helps on a high ping."));
	actions->addWidget(rollback_label);
	m_rollback_box = new QComboBox(online_page);
	m_rollback_box->setToolTip(rollback_label->toolTip());
	for (int i = 1; i <= MAX_ROLLBACK; i++)
		m_rollback_box->addItem(QString::number(i), i);
	m_rollback_box->setCurrentIndex(m_rollback_box->findData(std::clamp(Host::GetBaseIntSettingValue(SECTION, "Rollback", DEFAULT_ROLLBACK), 1, MAX_ROLLBACK)));
	actions->addWidget(m_rollback_box);
	actions->addSpacing(8);
	actions->addWidget(m_create_room_button);
	online->addLayout(actions);
	online->addWidget(make_rule(false));

	// ---- Direct connection: host waits on the port, the joiner types the host's address ----
	QHBoxLayout* direct_header = new QHBoxLayout();
	direct_header->addWidget(make_section(tr("DIRECT CONNECT")));
	direct_header->addStretch(1);
	m_show_ping = new QCheckBox(tr("Show the ping in the game"), online_page);
	m_show_ping->setToolTip(tr("Shows the ping to the other player in the game (rooms and direct connections)"));
	m_show_ping->setChecked(Host::GetBaseBoolSettingValue(SECTION, "ShowPing", true));
	connect(m_show_ping, &QCheckBox::toggled, this, [](bool on) {
		Host::SetBaseBoolSettingValue(SECTION, "ShowPing", on);
		Host::CommitBaseSettingChanges();
	});
	direct_header->addWidget(m_show_ping);
	online->addLayout(direct_header);
	QHBoxLayout* join_row = new QHBoxLayout();
	join_row->setSpacing(10);
	join_row->addWidget(new QLabel(tr("IP"), online_page));
	m_host_address = new QLineEdit(online_page);
	m_host_address->setPlaceholderText(tr("Host IP address, e.g. 203.0.113.5"));
	m_host_address->setToolTip(tr("The host tells you their public IP address and forwards UDP port %1 in their router.").arg(port));
	m_host_address->setText(QString::fromStdString(Host::GetBaseStringSettingValue(SECTION, "HostAddress", "")));
	join_row->addWidget(m_host_address, 1);
	m_join_button = make_action(tr("JOIN IP"));
	m_join_button->setToolTip(tr("Connect to this host as player 2"));
	join_row->addWidget(m_join_button);
	m_watch_direct_button = make_action(tr("SPECTATE"));
	m_watch_direct_button->setToolTip(tr("Watch the match of this host as a spectator (up to 4)."));
	join_row->addWidget(m_watch_direct_button);
	m_host_button = make_action(tr("HOST"));
	m_host_button->setToolTip(tr("Wait for the other player on UDP port %1, with the delay and rollback above.\n"
								 "Tell them your public IP address; the port must be forwarded in your router.")
								  .arg(port));
	join_row->addWidget(m_host_button);
	online->addLayout(join_row);

	m_lobby = new LobbyClient(this);
	m_room_refresh = new QTimer(this);
	m_room_refresh->setInterval(5000);
	connect(m_room_refresh, &QTimer::timeout, this, &RollbackLauncher::refreshRooms);
	m_room_heartbeat = new QTimer(this);
	m_room_heartbeat->setInterval(10000);
	connect(m_room_heartbeat, &QTimer::timeout, this, &RollbackLauncher::sendHeartbeat);
	connect(rooms_refresh, &QPushButton::clicked, this, &RollbackLauncher::refreshRooms);
	connect(m_room_list, &QTreeWidget::itemSelectionChanged, this, &RollbackLauncher::updateListButtons);
	connect(m_room_list, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
		if (item && item->data(0, ROLE_IS_MATCH).toBool())
			onWatchMatchClicked();
		else
			onJoinRoomClicked();
	});
	connect(m_join_room_button, &QPushButton::clicked, this, &RollbackLauncher::onJoinRoomClicked);
	connect(m_watch_button, &QPushButton::clicked, this, &RollbackLauncher::onWatchMatchClicked);
	connect(m_watch_direct_button, &QPushButton::clicked, this, &RollbackLauncher::onWatchDirectClicked);
	connect(m_create_room_button, &QPushButton::clicked, this, &RollbackLauncher::onCreateRoomClicked);

	// ---- Page: training ----------------------------------------------------------------------------------
	QVBoxLayout* training = nullptr;
	QFrame* training_page = make_page(tr("TRAINING"),
		tr("Practice on your own, offline: the game boots to the character select of practice mode, all "
		   "characters unlocked, with your button config."),
		&training);
	m_practice_button = make_action(tr("START PRACTICE"));
	training->addWidget(m_practice_button);
	training->addStretch(1);

	// ---- Page: challenges ------------------------------------------------------------------------------
	// Custom combo missions: the game starts the character's combo mission with the challenge's combo.
	QVBoxLayout* challenges = nullptr;
	QFrame* challenges_page = make_page(tr("CHALLENGES"),
		tr("Combo challenges. Pick one: the game starts the character's combo mission with that combo, and the "
		   "bar at the top shows your progress. Challenges come from the \"challenges\" folder (*.yaml files)."),
		&challenges);
	QHBoxLayout* ch_body = new QHBoxLayout();
	ch_body->setSpacing(14);
	m_challenge_list = new QTreeWidget(challenges_page);
	m_challenge_list->setHeaderHidden(true);
	m_challenge_list->setMinimumWidth(230);
	m_challenge_list->setMaximumWidth(280);
	m_challenge_list->setIconSize(QSize(28, 28));
	ch_body->addWidget(m_challenge_list);
	QVBoxLayout* ch_right = new QVBoxLayout();
	QHBoxLayout* ch_info_row = new QHBoxLayout();
	ch_info_row->setSpacing(14);
	m_challenge_portrait = new QLabel(challenges_page);
	m_challenge_portrait->setFixedSize(72, 72);
	m_challenge_portrait->setAlignment(Qt::AlignTop | Qt::AlignLeft);
	ch_info_row->addWidget(m_challenge_portrait, 0, Qt::AlignTop);
	m_challenge_info = new QLabel(challenges_page);
	m_challenge_info->setWordWrap(true);
	m_challenge_info->setTextFormat(Qt::RichText);
	m_challenge_info->setAlignment(Qt::AlignTop | Qt::AlignLeft);
	m_challenge_info->setMinimumHeight(160);
	ch_info_row->addWidget(m_challenge_info, 1);
	ch_right->addLayout(ch_info_row, 1);
	m_challenge_start = make_action(tr("START CHALLENGE"));
	m_challenge_start->setEnabled(false);
	ch_right->addWidget(m_challenge_start);
	QHBoxLayout* ch_actions = new QHBoxLayout();
	m_challenge_demo = new QPushButton(tr("Play demo"), challenges_page);
	m_challenge_demo->setObjectName(QStringLiteral("Tab"));
	m_challenge_demo->setEnabled(false);
	ch_actions->addWidget(m_challenge_demo);
	m_challenge_edit = new QPushButton(tr("Open editor"), challenges_page);
	m_challenge_edit->setObjectName(QStringLiteral("Tab"));
	m_challenge_edit->setToolTip(tr("Opens the chosen challenge in the editor (or a new one)."));
	ch_actions->addWidget(m_challenge_edit);
	ch_actions->addStretch(1);
	ch_right->addLayout(ch_actions);
	connect(m_challenge_edit, &QPushButton::clicked, this, &RollbackLauncher::openChallengeEditor);
	connect(m_challenge_demo, &QPushButton::clicked, this, [this]() {
		const QList<QTreeWidgetItem*> sel = m_challenge_list->selectedItems();
		const int index = sel.isEmpty() ? -1 : sel.first()->data(0, Qt::UserRole).toInt();
		if (index >= 0 && index < static_cast<int>(m_challenges.size()))
			startChallenge(m_challenges[static_cast<size_t>(index)], true);
	});
	ch_body->addLayout(ch_right, 1);
	challenges->addLayout(ch_body, 1);
	QHBoxLayout* ch_tools = new QHBoxLayout();
	m_challenge_errors = new QLabel(challenges_page);
	m_challenge_errors->setObjectName(QStringLiteral("Hint"));
	m_challenge_errors->setTextFormat(Qt::PlainText);
	m_challenge_errors->setWordWrap(true);
	ch_tools->addWidget(m_challenge_errors, 1);
	m_portraits_button = new QPushButton(tr("Generate thumbnails"), challenges_page);
	m_portraits_button->setObjectName(QStringLiteral("Tab"));
	m_portraits_button->setToolTip(tr("Takes the character pictures from your game: it starts once and goes through every "
									  "character's mission select screen (a few minutes), then closes by itself."));
	ch_tools->addWidget(m_portraits_button, 0, Qt::AlignBottom);
	challenges->addLayout(ch_tools);
	connect(m_portraits_button, &QPushButton::clicked, this, &RollbackLauncher::makePortraits);
	connect(m_challenge_list, &QTreeWidget::itemSelectionChanged, this, &RollbackLauncher::onChallengeSelected);
	connect(m_challenge_list, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
		if (item && item->data(0, Qt::UserRole).toInt() >= 0)
			onStartChallenge();
	});
	connect(m_challenge_start, &QPushButton::clicked, this, &RollbackLauncher::onStartChallenge);
	reloadChallenges();

	// ---- Page: button config ------------------------------------------------------------------------------
	// Like the game's CONTROLLER SETTINGS menu: one row per action with the PS2 button it is on. Click a row,
	// then press the button on your controller (the PCSX2 mapping of port 1 tells which PS2 button it is).
	QVBoxLayout* buttons = nullptr;
	QFrame* buttons_page = make_page(tr("BUTTON CONFIG"),
		tr("Click an action, then press the button for it on your controller, like in the game's menu. Set it "
		   "once: it is used for training and online, whether you are player 1 or player 2."),
		&buttons);

	// PlayStation button glyphs from PromptFont (SIL OFL, shipped with PCSX2); no artwork from the game.
	const int font_id = QFontDatabase::addApplicationFont(
		QString::fromStdString(EmuFolders::GetOverridableResourcePath("fonts" FS_OSPATH_SEPARATOR_STR "promptfont.otf")));
	const QStringList families = (font_id >= 0) ? QFontDatabase::applicationFontFamilies(font_id) : QStringList();
	m_glyph_font = families.isEmpty() ? QFont() : QFont(families.first());
	m_glyph_font.setPixelSize(22);

	QGridLayout* rows = new QGridLayout();
	rows->setHorizontalSpacing(12);
	rows->setVerticalSpacing(4);
	for (u32 action = 1; action < FucButtons::NUM_ACTIONS; action++)
	{
		QPushButton* row = new QPushButton(buttons_page);
		row->setObjectName(FucButtons::IsPracticeOnly(action) ? QStringLiteral("BindRowPractice") : QStringLiteral("BindRow"));
		row->setCheckable(true);
		row->setCursor(Qt::PointingHandCursor);
		row->setMinimumHeight(30);
		row->setAccessibleName(tr(FucButtons::ActionMenuName(action)));
		QHBoxLayout* row_layout = new QHBoxLayout(row);
		row_layout->setContentsMargins(12, 0, 10, 0);
		QLabel* name = new QLabel(tr(FucButtons::ActionMenuName(action)), row);
		name->setObjectName(QStringLiteral("BindName"));
		name->setAttribute(Qt::WA_TransparentForMouseEvents);
		row_layout->addWidget(name, 1);
		QLabel* glyph = new QLabel(row);
		glyph->setObjectName(QStringLiteral("BindGlyph"));
		glyph->setFont(m_glyph_font);
		glyph->setAttribute(Qt::WA_TransparentForMouseEvents);
		row_layout->addWidget(glyph);
		if (FucButtons::IsPracticeOnly(action))
			row->setToolTip(tr("Practice mode only"));
		m_action_rows[action] = row;
		m_action_glyphs[action] = glyph;
		const int index = static_cast<int>(action) - 1;
		rows->addWidget(row, index % ROWS_PER_COLUMN, index / ROWS_PER_COLUMN);
		connect(row, &QPushButton::clicked, this, [this, action]() {
			if (m_listening_action == static_cast<int>(action))
				stopListening();
			else
				startListening(action);
			// Qt toggled the button on click; the selection state is ours.
			m_action_rows[action]->setChecked(m_listening_action == static_cast<int>(action));
		});
	}
	buttons->addLayout(rows);

	QHBoxLayout* button_actions = new QHBoxLayout();
	m_bind_hint = new QLabel(buttons_page);
	m_bind_hint->setObjectName(QStringLiteral("Hint"));
	button_actions->addWidget(m_bind_hint, 1);
	QPushButton* reset_buttons = new QPushButton(tr("Reset to default"), buttons_page);
	reset_buttons->setObjectName(QStringLiteral("Tab"));
	button_actions->addWidget(reset_buttons);
	buttons->addLayout(button_actions);

	QHBoxLayout* controller_row = new QHBoxLayout();
	QLabel* controller_hint = new QLabel(
		tr("Buttons not recognized? Map your controller first: which of its buttons is which PS2 button."), buttons_page);
	controller_hint->setObjectName(QStringLiteral("Hint"));
	controller_hint->setWordWrap(true);
	controller_row->addWidget(controller_hint, 1);
	QPushButton* key_button = new QPushButton(tr("Map controller"), buttons_page);
	key_button->setObjectName(QStringLiteral("Tab"));
	controller_row->addWidget(key_button);
	buttons->addLayout(controller_row);
	buttons->addStretch(1);
	m_right_hold_timer = new QTimer(this);
	m_right_hold_timer->setSingleShot(true);
	m_right_hold_timer->setInterval(1000);
	connect(m_right_hold_timer, &QTimer::timeout, this, &RollbackLauncher::onRightHeld);
	loadButtonLayout();

	// ---- Page: settings (player profile and display) --------------------------------------------------------
	QVBoxLayout* display = nullptr;
	QFrame* display_page = make_page(tr("SETTINGS"), QString(), &display);
	auto make_settings_section = [display_page](const QString& text) {
		QLabel* l = new QLabel(text, display_page);
		l->setObjectName(QStringLiteral("Section"));
		return l;
	};
	auto make_settings_hint = [display_page](const QString& text) {
		QLabel* l = new QLabel(text, display_page);
		l->setObjectName(QStringLiteral("Hint"));
		l->setWordWrap(true);
		return l;
	};

	// Player: name (above the health bar and in the room list) and country (room list), asked on the first start.
	display->addWidget(make_settings_section(tr("PLAYER")));
	QHBoxLayout* name_row = new QHBoxLayout();
	name_row->setSpacing(0);
	QLabel* name_label = new QLabel(tr("Name"), display_page);
	name_label->setMinimumWidth(110);
	name_row->addWidget(name_label);
	m_player_name = new QLineEdit(display_page);
	SetupNameEdit(m_player_name);
	m_player_name->setText(QString::fromStdString(FucNames::Sanitize(Host::GetBaseStringSettingValue(SECTION, "PlayerName", ""))));
	m_player_name->setMinimumWidth(260);
	connect(m_player_name, &QLineEdit::editingFinished, this, [this]() {
		const std::string name = FucNames::Sanitize(m_player_name->text().toStdString());
		if (name.empty())
			return; // keeps the last name; HOST / JOIN ask for one
		Host::SetBaseStringSettingValue(SECTION, "PlayerName", name.c_str());
		Host::CommitBaseSettingChanges();
		FucNames::SetLocal(name);
	});
	name_row->addWidget(m_player_name);
	name_row->addStretch(1);
	display->addLayout(name_row);
	QHBoxLayout* country_row = new QHBoxLayout();
	country_row->setSpacing(0);
	QLabel* country_label = new QLabel(tr("Country"), display_page);
	country_label->setMinimumWidth(110);
	country_row->addWidget(country_label);
	m_country = new QComboBox(display_page);
	FillCountries(m_country, SavedCountry());
	m_country->setMinimumWidth(260);
	connect(m_country, &QComboBox::currentIndexChanged, this, [this]() {
		Host::SetBaseStringSettingValue(SECTION, "Country", m_country->currentData().toString().toUtf8().constData());
		Host::CommitBaseSettingChanges();
	});
	country_row->addWidget(m_country);
	country_row->addStretch(1);
	display->addLayout(country_row);
	display->addWidget(make_settings_hint(tr("Your name is shown above your health bar and in the room list, the "
											 "country next to it in the room list.")));
	display->addSpacing(10);

	display->addWidget(make_settings_section(tr("DISPLAY")));
	QHBoxLayout* res_row = new QHBoxLayout();
	res_row->setSpacing(0);
	QLabel* res_label = new QLabel(tr("Resolution"), display_page);
	res_label->setMinimumWidth(110);
	res_row->addWidget(res_label);
	m_resolution = new QComboBox(display_page);
	const std::string saved_res = Host::GetBaseStringSettingValue(SECTION, "Resolution", "");
	for (size_t i = 0; i < RESOLUTIONS.size(); i++)
	{
		const auto [w, h] = RESOLUTIONS[i];
		m_resolution->addItem(QStringLiteral("%1 x %2").arg(w).arg(h), static_cast<int>(i));
		if (saved_res == fmt::format("{}x{}", w, h))
			m_resolution->setCurrentIndex(static_cast<int>(i));
	}
	if (saved_res.empty())
		m_resolution->setCurrentIndex(DEFAULT_RESOLUTION);
	m_resolution->setMinimumWidth(180);
	res_row->addWidget(m_resolution);
	res_row->addStretch(1);
	display->addLayout(res_row);

	QHBoxLayout* mode_row = new QHBoxLayout();
	mode_row->setSpacing(0);
	QLabel* mode_label = new QLabel(tr("Mode"), display_page);
	mode_label->setMinimumWidth(110);
	mode_row->addWidget(mode_label);
	QButtonGroup* mode_group = new QButtonGroup(this);
	m_mode_window = new QPushButton(tr("Window"), display_page);
	m_mode_fullscreen = new QPushButton(tr("Fullscreen"), display_page);
	for (QPushButton* b : {m_mode_window, m_mode_fullscreen})
	{
		b->setObjectName(QStringLiteral("Delay"));
		b->setCheckable(true);
		b->setMinimumWidth(110);
		mode_group->addButton(b);
		mode_row->addWidget(b);
	}
	(Host::GetBaseBoolSettingValue(SECTION, "Fullscreen", false) ? m_mode_fullscreen : m_mode_window)->setChecked(true);
	mode_row->addStretch(1);
	display->addLayout(mode_row);

	m_display_info = make_settings_hint(QString());
	m_display_info->setWordWrap(false);
	display->addWidget(m_display_info);
	display->addWidget(make_settings_hint(tr("Resolution of the game picture (4:3, like the original). The game is "
											 "rendered at least this sharp; in a window it gets exactly this size, in "
											 "fullscreen it fills the screen height.")));

	// ---- Challenges ----
	display->addSpacing(12);
	display->addWidget(make_settings_section(tr("CHALLENGES")));
	m_motion_notation = new QCheckBox(tr("Motion notation"), display_page);
	m_motion_notation->setChecked(ChallengeEditor::PictureNotation());
	connect(m_motion_notation, &QCheckBox::toggled, this, [this](bool on) {
		Host::SetBaseBoolSettingValue(SECTION, "ChallengePictures", on);
		Host::CommitBaseSettingChanges();
		onChallengeSelected();
		if (m_challenge_editor)
			m_challenge_editor->syncNotation();
	});
	display->addWidget(m_motion_notation);
	display->addWidget(make_settings_hint(tr("Moves as arrows (%1) instead of numpad notation (236B): on the challenge "
											 "page and in the editor.").arg(ChallengeEditor::ArrowText("236B"))));
	display->addStretch(1);
	auto update_display_info = [this]() {
		const auto [w, h] = RESOLUTIONS[static_cast<size_t>(m_resolution->currentData().toInt())];
		const int scale = UpscaleForHeight(h);
		m_display_info->setText(tr("Rendered at %1x internal resolution (%2 x %3).   Alt+Enter switches window/fullscreen in game.")
									.arg(scale)
									.arg(640 * scale)
									.arg(480 * scale));
		Host::SetBaseStringSettingValue(SECTION, "Resolution", fmt::format("{}x{}", w, h).c_str());
		Host::SetBaseBoolSettingValue(SECTION, "Fullscreen", m_mode_fullscreen->isChecked());
		Host::CommitBaseSettingChanges();
	};
	connect(m_resolution, &QComboBox::currentIndexChanged, this, update_display_info);
	connect(mode_group, &QButtonGroup::buttonClicked, this, update_display_info);
	update_display_info();

	QPushButton* menu_online = add_menu_entry(tr("ONLINE"), online_scroll);
	add_menu_entry(tr("TRAINING"), training_page);
	add_menu_entry(tr("CHALLENGES"), challenges_page);
	add_menu_entry(tr("BUTTON CONFIG"), buttons_page);
	add_menu_entry(tr("SETTINGS"), display_page);
	menu->addStretch(1);
	QPushButton* menu_quit = add_menu_entry(tr("QUIT"), nullptr);
	menu_quit->setCheckable(false);
	menu_online->setChecked(true);
	m_pages->setCurrentIndex(0);

	// ---- Footer: files ---------------------------------------------------------------------------------------
	QFrame* rule2 = new QFrame(this);
	rule2->setObjectName(QStringLiteral("Rule"));
	root->addWidget(rule2);
	QHBoxLayout* footer = new QHBoxLayout();
	footer->setSpacing(28);
	m_bios_status = new QLabel(this);
	m_bios_status->setObjectName(QStringLiteral("Status"));
	m_game_status = new QLabel(this);
	m_game_status->setObjectName(QStringLiteral("Status"));
	auto make_browse = [this](const QString& tip) {
		QPushButton* b = new QPushButton(tr("Browse..."), this);
		b->setObjectName(QStringLiteral("Tab"));
		b->setToolTip(tip);
		b->setCursor(Qt::PointingHandCursor);
		return b;
	};
	QPushButton* bios_browse = make_browse(tr("Choose your PS2 BIOS file (it is copied into the \"bios\" folder)"));
	QPushButton* game_browse = make_browse(tr("Choose your disc image of Fate/unlimited codes (it stays where it is)"));
	footer->addWidget(m_bios_status);
	footer->addWidget(bios_browse);
	footer->addSpacing(16);
	footer->addWidget(m_game_status);
	footer->addWidget(game_browse);
	footer->addStretch(1);
	connect(bios_browse, &QPushButton::clicked, this, &RollbackLauncher::onBrowseBios);
	connect(game_browse, &QPushButton::clicked, this, &RollbackLauncher::onBrowseGame);
	QLabel* footer_hint = new QLabel(tr("Fullscreen: Alt+Enter\nEnd a game: close the game window"), this);
	footer_hint->setObjectName(QStringLiteral("Hint"));
	footer->addWidget(footer_hint);
	// The three help buttons as one tight group, so the hint keeps its room.
	QHBoxLayout* help_buttons = new QHBoxLayout();
	help_buttons->setSpacing(8);
	// Problems: players send the newest performance report (no addresses, paths or names in it) and, for
	// desyncs, emulog.txt.
	QPushButton* logs_button = new QPushButton(tr("Logs"), this);
	logs_button->setObjectName(QStringLiteral("Tab"));
	logs_button->setCursor(Qt::PointingHandCursor);
	logs_button->setToolTip(tr("Opens the logs folder.\nStutter or slowdown: send the newest perf-....txt file.\n"
							   "Desync: also send emulog.txt (it contains the other player's IP address)."));
	connect(logs_button, &QPushButton::clicked, this, []() {
		QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(EmuFolders::Logs)));
	});
	help_buttons->addWidget(logs_button);
	// Known problems and the optional GitHub path for reports (needs a GitHub account; the zip works without).
	QPushButton* issues_button = new QPushButton(tr("Issues"), this);
	issues_button->setObjectName(QStringLiteral("Tab"));
	issues_button->setCursor(Qt::PointingHandCursor);
	issues_button->setToolTip(tr("Opens the list of known problems on GitHub in your browser.\n"
								 "With a GitHub account you can attach your bug report zip there."));
	connect(issues_button, &QPushButton::clicked, this, []() {
		QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/rmikorow/mawarunco/issues")));
	});
	help_buttons->addWidget(issues_button);
	// Bug reports: the description and the cleaned logs in one zip, which the player hands on (nothing is sent).
	QPushButton* report_button = new QPushButton(tr("Report a bug"), this);
	report_button->setObjectName(QStringLiteral("Tab"));
	report_button->setCursor(Qt::PointingHandCursor);
	report_button->setToolTip(tr("Packs your description and recent logs into one zip (IP addresses and your user name "
								 "removed) for the developer. Nothing is sent."));
	connect(report_button, &QPushButton::clicked, this, &RollbackLauncher::onReportBugClicked);
	help_buttons->addWidget(report_button);
	footer->addLayout(help_buttons);
	root->addLayout(footer);

	connect(m_host_button, &QPushButton::clicked, this, &RollbackLauncher::onHostClicked);
	connect(m_join_button, &QPushButton::clicked, this, &RollbackLauncher::onJoinClicked);
	connect(m_host_address, &QLineEdit::returnPressed, this, [this]() {
		if (m_join_button->isEnabled())
			onJoinClicked();
	});
	connect(m_host_address, &QLineEdit::textChanged, this, &RollbackLauncher::updateDirectButtons);
	updateDirectButtons();
	connect(m_practice_button, &QPushButton::clicked, this, &RollbackLauncher::onPracticeClicked);
	connect(key_button, &QPushButton::clicked, this, &RollbackLauncher::onKeyConfigClicked);
	connect(reset_buttons, &QPushButton::clicked, this, [this]() {
		stopListening();
		saveButtonLayout(FucButtons::Default());
	});
	connect(menu_quit, &QPushButton::clicked, this, &QWidget::close);
	connect(m_pages, &QStackedWidget::currentChanged, this, &RollbackLauncher::updateRoomRefresh);

	// Out of the way while a game runs, back when it has ended.
	connect(g_emu_thread, &EmuThread::onVMStarted, this, &QWidget::hide);
	connect(g_emu_thread, &EmuThread::onVMStarted, this, &RollbackLauncher::applyWindowSize);
	connect(g_emu_thread, &EmuThread::onVMStopped, this, &RollbackLauncher::showAgain);

	refreshStatus();

	// A moment after the window is up: on the first start the player profile, then the update check, once per
	// start ([Launcher] CheckForUpdates = false: never). One after the other, so the two dialogs never overlap.
	m_update = std::make_unique<LauncherUpdate>(this);
	QTimer::singleShot(300, this, [this]() {
		if (m_player_name->text().trimmed().isEmpty() && !QtHost::IsVMValid())
			editPlayerProfile();
		if (Host::GetBaseBoolSettingValue(SECTION, "CheckForUpdates", true))
			QTimer::singleShot(1200, this, &RollbackLauncher::checkForUpdate);
	});
}

bool RollbackLauncher::editPlayerProfile()
{
	QDialog dialog(this);
	dialog.setObjectName(QStringLiteral("BugReport")); // same dark background
	dialog.setWindowTitle(tr("Welcome to Mawarunco"));
	dialog.setMinimumWidth(460);
	QVBoxLayout* l = new QVBoxLayout(&dialog);
	l->setSpacing(12);
	l->setContentsMargins(22, 18, 22, 16);
	QLabel* title = new QLabel(tr("WHO ARE YOU?"), &dialog);
	title->setObjectName(QStringLiteral("PageTitle"));
	l->addWidget(title);
	QLabel* text = new QLabel(tr("Your name is shown above your health bar and in the room list, your country next to "
								 "it in the room list. You can change both later under SETTINGS."),
		&dialog);
	text->setObjectName(QStringLiteral("Hint"));
	text->setWordWrap(true);
	l->addWidget(text);
	QFormLayout* form = new QFormLayout();
	form->setHorizontalSpacing(14);
	form->setVerticalSpacing(10);
	QLineEdit* name = new QLineEdit(&dialog);
	SetupNameEdit(name);
	name->setText(m_player_name->text());
	form->addRow(tr("Name"), name);
	QComboBox* country = new QComboBox(&dialog);
	FillCountries(country, m_country->currentData().toString());
	form->addRow(tr("Country"), country);
	l->addLayout(form);
	QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
	QPushButton* ok = buttons->addButton(tr("Save"), QDialogButtonBox::AcceptRole);
	ok->setDefault(true);
	const auto update_ok = [name, ok]() { ok->setEnabled(!FucNames::Sanitize(name->text().toStdString()).empty()); };
	connect(name, &QLineEdit::textChanged, &dialog, update_ok);
	update_ok();
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	l->addWidget(buttons);
	name->setFocus();
	if (dialog.exec() != QDialog::Accepted)
		return false;

	const std::string saved = FucNames::Sanitize(name->text().toStdString());
	if (saved.empty())
		return false;
	Host::SetBaseStringSettingValue(SECTION, "PlayerName", saved.c_str());
	FucNames::SetLocal(saved);
	m_player_name->setText(QString::fromStdString(saved));
	// Also saves the country (the box writes it on change); written here too in case the index stays the same.
	m_country->setCurrentIndex(std::max(m_country->findData(country->currentData()), 0));
	Host::SetBaseStringSettingValue(SECTION, "Country", m_country->currentData().toString().toUtf8().constData());
	Host::CommitBaseSettingChanges();
	return true;
}

void RollbackLauncher::checkForUpdate()
{
	m_update->check([this](std::optional<LauncherUpdate::Release> release) {
		m_release = std::move(release);
		if (!m_release)
			return;
		m_update_button->setText(tr("UPDATE TO %1").arg(m_release->tag));
		m_update_button->setToolTip(tr("Mawarunco %1 is available. Click to download and install it.").arg(m_release->tag));
		m_update_button->show();
		// Ask once per start (nothing is downloaded before the player agrees); "Later" keeps the button.
		if (isVisible() && !QtHost::IsVMValid())
			onUpdateClicked();
	});
}

void RollbackLauncher::onUpdateClicked()
{
	if (!m_release || QtHost::IsVMValid())
		return;
	const LauncherUpdate::Release release = *m_release;
#ifdef _WIN32
	const bool installable = !release.archive_url.empty() && !release.checksum_url.empty();
#else
	const bool installable = false; // the Linux AppImage is replaced by hand: the release page has it
#endif
	QMessageBox box(QMessageBox::Question, windowTitle(),
		installable ?
			tr("A new patch is available: Mawarunco %1 (you have %2).\n\nDownload and install it now? Mawarunco "
			   "closes and starts again. Your settings, BIOS, game and own challenges stay.")
				.arg(release.tag, QString::fromUtf8(BuildVersion::GitRev)) :
			tr("A new version is available: Mawarunco %1 (you have %2).\n\nOpen the release page to download it?")
				.arg(release.tag, QString::fromUtf8(BuildVersion::GitRev)),
		QMessageBox::Yes | QMessageBox::No, this);
	box.setDetailedText(release.notes);
	box.setDefaultButton(QMessageBox::Yes);
	box.button(QMessageBox::No)->setText(tr("Later"));
	if (box.exec() != QMessageBox::Yes)
		return;
	if (!installable)
	{
		// A release without the update archive: the release page has the setup.
		QDesktopServices::openUrl(QUrl(release.page_url));
		return;
	}
	QString error;
	if (!m_update->install(release, this, &error))
	{
		QMessageBox fail(QMessageBox::Warning, windowTitle(),
			tr("The update could not be installed: %1\n\nYou can download it from the release page instead.").arg(error),
			QMessageBox::Ok, this);
		QPushButton* open = fail.addButton(tr("Open release page"), QMessageBox::ActionRole);
		fail.exec();
		if (fail.clickedButton() == open)
			QDesktopServices::openUrl(QUrl(release.page_url));
		return;
	}
	// The updater waits for this process to end.
	close();
}

void RollbackLauncher::onReportBugClicked()
{
	// Same choices as the GitHub bug report form (.github/ISSUE_TEMPLATE/bug_report.yml).
	static constexpr const char* AREAS[] = {"Online match", "Spectating", "Training", "Challenges",
		"Start window / lobby", "Installation / update", "Somewhere else"};
	static constexpr const char* OFTEN[] = {"Every time", "Sometimes", "Once so far"};

	QDialog dialog(this);
	dialog.setObjectName(QStringLiteral("BugReport"));
	dialog.setWindowTitle(tr("Report a bug"));
	dialog.setMinimumWidth(560);
	QVBoxLayout* l = new QVBoxLayout(&dialog);
	l->setSpacing(10);
	QLabel* text = new QLabel(
		tr("Mawarunco packs your description, recent logs, settings and system information into one zip file. "
		   "IP addresses, your Windows user name, the computer name and the last host address are removed first; "
		   "you can open the zip and check every file.\n\n"
		   "Nothing is sent: you give the file to the developer yourself, e.g. in a Discord message."),
		&dialog);
	text->setWordWrap(true);
	l->addWidget(text);
	QFormLayout* form = new QFormLayout();
	form->setLabelAlignment(Qt::AlignRight | Qt::AlignTop);
	QLineEdit* title = new QLineEdit(&dialog);
	title->setMaxLength(120);
	title->setPlaceholderText(tr("e.g. Desync after a super move"));
	form->addRow(tr("Title"), title);
	QComboBox* area = new QComboBox(&dialog);
	for (const char* a : AREAS)
		area->addItem(QString::fromUtf8(a));
	form->addRow(tr("Where?"), area);
	QPlainTextEdit* what = new QPlainTextEdit(&dialog);
	what->setPlaceholderText(tr("What did you expect, and what happened instead? Online: your opponent's version, "
								"delay and rollback."));
	what->setMinimumHeight(90);
	form->addRow(tr("What happened?"), what);
	QPlainTextEdit* steps = new QPlainTextEdit(&dialog);
	steps->setPlaceholderText(tr("1. Host a room with delay 2\n2. Pick Saber vs. Archer\n3. ..."));
	steps->setMinimumHeight(70);
	form->addRow(tr("Steps"), steps);
	QComboBox* often = new QComboBox(&dialog);
	for (const char* o : OFTEN)
		often->addItem(QString::fromUtf8(o));
	often->setCurrentIndex(1);
	form->addRow(tr("How often?"), often);
	l->addLayout(form);
	QCheckBox* dump = new QCheckBox(tr("Include the newest crash dump, if Mawarunco crashed (program memory)"), &dialog);
	dump->setChecked(true);
	l->addWidget(dump);
	QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
	QPushButton* create = buttons->addButton(tr("Create zip"), QDialogButtonBox::AcceptRole);
	create->setDefault(true);
	create->setEnabled(false);
	connect(what, &QPlainTextEdit::textChanged, &dialog,
		[what, create]() { create->setEnabled(!what->toPlainText().trimmed().isEmpty()); });
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	l->addWidget(buttons);
	if (dialog.exec() != QDialog::Accepted)
		return;

	BugReport::Options options;
	const QScreen* screen = this->screen();
	options.system_info = QStringLiteral("OS: %1 (%2)\nCPU architecture: %3\nQt: %4\nScreen: %5x%6 @ %7 Hz")
							  .arg(QSysInfo::prettyProductName(), QSysInfo::kernelVersion(),
								  QSysInfo::currentCpuArchitecture(), QString::fromUtf8(qVersion()))
							  .arg(screen ? screen->size().width() : 0)
							  .arg(screen ? screen->size().height() : 0)
							  .arg(screen ? qRound(screen->refreshRate()) : 0)
							  .toStdString();
	options.include_crash_dump = dump->isChecked();
	{
		const QString t = title->text().trimmed();
		const QString st = steps->toPlainText().trimmed();
		options.report_text = QStringLiteral("Title: %1\nWhere: %2\nHow often: %3\n\nWhat happened:\n%4\n%5")
								  .arg(t.isEmpty() ? QStringLiteral("(none)") : t, area->currentText(), often->currentText(),
									  what->toPlainText().trimmed(),
									  st.isEmpty() ? QString() : QStringLiteral("\nSteps:\n%1\n").arg(st))
								  .toStdString();
	}
	Error error;
	const std::optional<BugReport::Result> report = BugReport::Create(options, &error);
	if (!report)
	{
		QMessageBox::warning(this, windowTitle(),
			tr("The report could not be created: %1").arg(QString::fromStdString(error.GetDescription())));
		return;
	}
	const QString zip = QDir::toNativeSeparators(QString::fromStdString(report->zip_path));

	// The zip, selected in Explorer, ready to be dragged into a message.
#ifdef _WIN32
	QProcess explorer;
	explorer.setProgram(QStringLiteral("explorer.exe"));
	explorer.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(zip)); // explorer wants the quotes after the comma
	explorer.startDetached();
#else
	QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(EmuFolders::Logs)));
#endif

	QMessageBox::information(this, windowTitle(),
		tr("The report is ready:\n%1\n\nIt is selected in the window that opened. Send this file to the developer "
		   "(e.g. as a Discord message). It contains only text files (and a crash dump, if you included one).")
			.arg(zip));
}

void RollbackLauncher::reloadChallenges()
{
	if (m_motion_notation && m_motion_notation->isChecked() != ChallengeEditor::PictureNotation())
	{
		// Changed in the editor.
		const QSignalBlocker block(m_motion_notation);
		m_motion_notation->setChecked(ChallengeEditor::PictureNotation());
	}
	std::vector<std::string> problems;
	m_challenges = Challenges::LoadFolder(Challenges::Folder(), &problems);
	m_challenge_list->clear();
	QTreeWidgetItem* first = nullptr;
	for (const Challenges::Character& chr : Challenges::Characters())
	{
		QTreeWidgetItem* parent = nullptr;
		for (size_t i = 0; i < m_challenges.size(); i++)
		{
			if (m_challenges[i].character != chr.name)
				continue;
			if (!parent)
			{
				parent = new QTreeWidgetItem(m_challenge_list, {QString::fromUtf8(chr.name)});
				parent->setIcon(0, QIcon(ChallengeEditor::Portrait(chr.name, 28)));
				parent->setData(0, Qt::UserRole, -1);
				parent->setFlags(Qt::ItemIsEnabled);
				parent->setExpanded(true);
			}
			// Own challenges (custom.yaml, recorded.yaml, ...) show where they are from: an edited copy of a built-in
			// one has the same name.
			QString label = QString::fromStdString(m_challenges[i].name);
			if (m_challenges[i].file != "default.yaml")
				label += QStringLiteral("  (%1)").arg(QString::fromStdString(std::string(Path::GetFileTitle(m_challenges[i].file))));
			QTreeWidgetItem* item = new QTreeWidgetItem(parent, {label});
			item->setData(0, Qt::UserRole, static_cast<int>(i));
			if (!first)
				first = item;
		}
	}
	m_challenge_list->expandAll();
	QString status = m_challenges.empty() ? tr("No challenges found in %1").arg(QString::fromStdString(Challenges::Folder())) :
	                                        tr("%1 challenges.").arg(m_challenges.size());
	for (const std::string& p : problems)
		status += QStringLiteral("\n") + QString::fromStdString(p);
	m_challenge_errors->setText(status);
	if (first)
		first->setSelected(true);
	else
		onChallengeSelected();
}

void RollbackLauncher::onChallengeSelected()
{
	const QList<QTreeWidgetItem*> sel = m_challenge_list->selectedItems();
	const int index = sel.isEmpty() ? -1 : sel.first()->data(0, Qt::UserRole).toInt();
	if (index < 0 || index >= static_cast<int>(m_challenges.size()))
	{
		m_challenge_info->setText(QString());
		m_challenge_portrait->clear();
		m_challenge_start->setEnabled(false);
		m_challenge_demo->setEnabled(false);
		return;
	}
	const Challenges::Challenge& c = m_challenges[static_cast<size_t>(index)];
	m_challenge_portrait->setPixmap(ChallengeEditor::Portrait(c.character, 72));
	QStringList steps;
	for (const Challenges::Step& st : c.steps)
	{
		const QString text = ChallengeEditor::InputText(st.input).toHtmlEscaped();
		if (st.follow_up && !steps.isEmpty())
			steps.back() += QStringLiteral("~") + text; // a follow-up joins its move: 236A~236A
		else
			steps << text;
	}
	const QString stars = (c.difficulty > 0) ? QString(c.difficulty, QChar(0x2605)) + QString(5 - c.difficulty, QChar(0x2606)) : QString();
	m_challenge_info->setText(
		QStringLiteral("<div style='font-size:20px; font-weight:700; color:#f3e7c4'>%1</div>"
					   "<div style='color:#c8a24a; letter-spacing:2px'>%2 &nbsp; %3</div><br>"
					   "<div style='color:#cfc6b8'>%4</div><br>"
					   "<div style='font-size:20px; color:#ffffff'>%5</div><br>"
					   "<div style='color:#a99f93; font-size:11px'>%6 steps &nbsp;&middot;&nbsp; %7</div>")
			.arg(QString::fromStdString(c.name).toHtmlEscaped(), QString::fromStdString(c.character).toHtmlEscaped(), stars,
				QString::fromStdString(c.description).toHtmlEscaped(), steps.join(QStringLiteral(" &rsaquo; ")))
			.arg(c.steps.size())
			.arg(QString::fromStdString(c.file).toHtmlEscaped()));
	m_challenge_start->setEnabled(!QtHost::IsVMValid());
	const bool demo = Challenges::HasDemo(c);
	m_challenge_demo->setEnabled(demo && !QtHost::IsVMValid());
	m_challenge_demo->setToolTip(demo ? tr("Watch a clear of this challenge (does not count as cleared; START stops it).") :
	                                    tr("No demo yet: clear this challenge once, then it has one."));
}

void RollbackLauncher::onStartChallenge()
{
	const QList<QTreeWidgetItem*> sel = m_challenge_list->selectedItems();
	const int index = sel.isEmpty() ? -1 : sel.first()->data(0, Qt::UserRole).toInt();
	if (index < 0 || index >= static_cast<int>(m_challenges.size()) || QtHost::IsVMValid())
		return;
	// The game opens the character's mission select screen; there challenge mode lists all challenges of the
	// character (starting with this one) and starts the chosen one.
	startChallenge(m_challenges[static_cast<size_t>(index)], false);
}

void RollbackLauncher::startChallenge(const Challenges::Challenge& challenge, bool demo, bool button_test)
{
	if (QtHost::IsVMValid())
	{
		QMessageBox::information(this, windowTitle(), tr("The game is running. Close it first."));
		return;
	}
	const std::string script = Challenges::BootScript(challenge.character);
	if (script.empty())
		return;
	// The game opens the character's mission select screen; there challenge mode lists all challenges of the
	// character (starting with this one; an unsaved one from the editor is added) and starts the chosen one.
	std::vector<Challenges::Challenge> all = m_challenges;
	bool found = false;
	for (Challenges::Challenge& c : all)
	{
		if (c.character == challenge.character && c.name == challenge.name && c.file == challenge.file)
		{
			c = challenge;
			found = true;
		}
	}
	if (!found)
		all.push_back(challenge);
	Challenges::SetMode(std::move(all), challenge);
	if (demo)
		Challenges::SetDemo(true);
	Challenges::SetButtonTest(button_test);
	if (!boot(std::string(), script.c_str()))
		Challenges::ClearMode();
}

void RollbackLauncher::makePortraits()
{
	if (QtHost::IsVMValid())
	{
		QMessageBox::information(this, windowTitle(), tr("The game is running. Close it first."));
		return;
	}
	const std::string script = Challenges::PortraitScript();
	if (script.empty() || !boot(std::string(), script.c_str()))
		return;
	m_making_portraits = true;
	// The script ends on the last character: then the game closes by itself.
	QTimer* poll = new QTimer(this);
	connect(poll, &QTimer::timeout, this, [this, poll]() {
		if (!m_making_portraits)
		{
			poll->deleteLater();
			return;
		}
		if (QtHost::IsVMValid() && !BootShortcut::IsActive())
		{
			m_making_portraits = false;
			poll->deleteLater();
			// The last screenshot is written on the GS thread: give it a moment.
			QTimer::singleShot(1500, this, []() { g_emu_thread->shutdownVM(false); });
		}
	});
	poll->start(500);
}

void RollbackLauncher::openChallengeEditor()
{
	if (!m_challenge_editor)
	{
		m_challenge_editor = new ChallengeEditor(this);
		connect(m_challenge_editor, &ChallengeEditor::challengesChanged, this, &RollbackLauncher::reloadChallenges);
		// Files may also have been changed by hand (Open folder): read them again when the editor closes.
		connect(m_challenge_editor, &QDialog::finished, this, &RollbackLauncher::reloadChallenges);
		connect(m_challenge_editor, &ChallengeEditor::testRequested, this,
			[this](const Challenges::Challenge& c, bool button_test) { startChallenge(c, false, button_test); });
		connect(m_challenge_editor, &ChallengeEditor::demoRequested, this,
			[this](const Challenges::Challenge& c) { startChallenge(c, true); });
	}
	const QList<QTreeWidgetItem*> sel = m_challenge_list->selectedItems();
	const int index = sel.isEmpty() ? -1 : sel.first()->data(0, Qt::UserRole).toInt();
	if (index >= 0 && index < static_cast<int>(m_challenges.size()))
		m_challenge_editor->openChallenge(m_challenges[static_cast<size_t>(index)]);
	else
		m_challenge_editor->newChallenge(sel.isEmpty() ? std::string(Challenges::Characters().front().name) :
														 sel.first()->text(0).toStdString()); // a character's row
	m_challenge_editor->refreshPortraits();
	m_challenge_editor->syncNotation();
	// Maximized: the move lists and the combo get the whole screen.
	m_challenge_editor->showMaximized();
	m_challenge_editor->raise();
	m_challenge_editor->activateWindow();
}

void RollbackLauncher::loadButtonLayout()
{
	// PromptFont glyphs in FucButtons button order: square, triangle, circle, cross, L1, L2, R1, R2.
	static constexpr std::array<const char*, FucButtons::NUM_BUTTONS> glyphs = {ICON_PF_BUTTON_SQUARE,
		ICON_PF_BUTTON_TRIANGLE, ICON_PF_BUTTON_CIRCLE, ICON_PF_BUTTON_CROSS, ICON_PF_LEFT_SHOULDER_L1,
		ICON_PF_LEFT_TRIGGER_L2, ICON_PF_RIGHT_SHOULDER_R1, ICON_PF_RIGHT_TRIGGER_R2};
	const FucButtons::Layout& layout = FucButtons::GetLocal();
	for (u32 action = 1; action < FucButtons::NUM_ACTIONS; action++)
	{
		const u32 button = FucButtons::ButtonForAction(layout, action);
		m_action_glyphs[action]->setText((button < FucButtons::NUM_BUTTONS) ? QString::fromUtf8(glyphs[button]) : QString());
		m_action_glyphs[action]->setToolTip((button < FucButtons::NUM_BUTTONS) ? tr(FucButtons::ButtonName(button)) : QString());
	}
}

void RollbackLauncher::saveButtonLayout(const FucButtons::Layout& layout)
{
	FucButtons::SetLocal(layout);
	Host::SetBaseStringSettingValue(SECTION, "ButtonLayout", FucButtons::ToString(layout).c_str());
	Host::CommitBaseSettingChanges();
	loadButtonLayout();
}

void RollbackLauncher::startListening(u32 action)
{
	if (action < 1 || action >= FucButtons::NUM_ACTIONS)
	{
		stopListening();
		return;
	}

	// Already listening: only move the selection (the hook and held buttons stay).
	if (m_listening_action >= 0)
	{
		m_right_hold_timer->stop();
		stopFade();
		m_action_rows[static_cast<size_t>(m_listening_action)]->setChecked(false);
	}
	else
	{
		m_pressed.clear();
		qApp->installEventFilter(this);
		InputManager::SetHook([this](InputBindingKey key, float value) {
			QMetaObject::invokeMethod(this, "onBindingInput", Qt::QueuedConnection, Q_ARG(InputBindingKey, key), Q_ARG(float, value));
			return InputInterceptHook::CallbackResult::StopProcessingEvent;
		});
	}

	m_listening_action = static_cast<int>(action);
	m_action_rows[action]->setChecked(true);
	m_bind_hint->setText(tr("Press a button for %1.   D-pad: move, hold right: clear, Esc: stop")
							 .arg(tr(FucButtons::ActionMenuName(action))));
}

void RollbackLauncher::stopListening()
{
	if (m_listening_action < 0)
		return;
	InputManager::RemoveHook();
	qApp->removeEventFilter(this);
	m_right_hold_timer->stop();
	stopFade();
	m_action_rows[static_cast<size_t>(m_listening_action)]->setChecked(false);
	m_listening_action = -1;
	m_pressed.clear();
	m_bind_hint->clear();
}

void RollbackLauncher::moveSelection(int delta)
{
	const int action = std::clamp(m_listening_action + delta, 1, static_cast<int>(FucButtons::NUM_ACTIONS) - 1);
	startListening(static_cast<u32>(action));
}

void RollbackLauncher::startFade()
{
	// The selected action's button glyph fades out while right is held; it is gone when the hold clears it.
	stopFade();
	QLabel* glyph = m_action_glyphs[static_cast<size_t>(m_listening_action)];
	if (glyph->text().isEmpty())
		return;
	QGraphicsOpacityEffect* effect = new QGraphicsOpacityEffect(glyph);
	glyph->setGraphicsEffect(effect); // the label owns the effect
	m_fading_glyph = glyph;
	m_fade = new QPropertyAnimation(effect, "opacity", this);
	m_fade->setDuration(m_right_hold_timer->interval());
	m_fade->setStartValue(1.0);
	m_fade->setEndValue(0.0);
	m_fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void RollbackLauncher::stopFade()
{
	if (m_fade)
		m_fade->stop(); // deletes itself
	if (m_fading_glyph)
		m_fading_glyph->setGraphicsEffect(nullptr); // full opacity again
	m_fading_glyph = nullptr;
}

void RollbackLauncher::onRightHeld()
{
	// Holding right for a second clears the selected action (no button), like an empty slot in the game.
	if (m_listening_action < 0)
		return;
	FucButtons::Layout layout = FucButtons::GetLocal();
	const u32 button = FucButtons::ButtonForAction(layout, static_cast<u32>(m_listening_action));
	if (button < FucButtons::NUM_BUTTONS)
		layout[button] = 0;
	stopFade();
	saveButtonLayout(layout);
}

void RollbackLauncher::onBindingInput(InputBindingKey key, float value)
{
	if (m_listening_action < 0)
		return;

	// Press/release tracking per input (direction masked), so a held button does not trigger again on
	// the next row and a release can end the hold-right gesture.
	const u64 id = key.MaskDirection().bits;
	if (std::abs(value) < 0.5f)
	{
		const auto it = m_pressed.find(id);
		if (it == m_pressed.end())
			return;
		const Role role = it->second;
		m_pressed.erase(it);
		if (role == Role::Right && m_right_hold_timer->isActive())
		{
			// A short press to the right: next column.
			m_right_hold_timer->stop();
			stopFade();
			if (m_listening_action <= ROWS_PER_COLUMN)
				moveSelection(ROWS_PER_COLUMN);
		}
		return;
	}
	if (m_pressed.contains(id))
		return;

	// The binding string as PCSX2 stores it (half axes such as triggers carry their direction).
	InputBindingKey bound = key;
	bound.modifier = (value < 0.0f) ? InputModifier::Negate : InputModifier::None;
	const std::string binding = InputManager::ConvertInputBindingKeyToString(InputBindingInfo::Type::Button, bound);
	if (binding == "Keyboard/Escape")
	{
		stopListening();
		return;
	}
	auto mapped_to = [&binding](const char* pad_key) {
		for (const std::string& entry : Host::GetBaseStringListSetting("Pad1", pad_key))
		{
			if (entry == binding)
				return true;
		}
		return false;
	};

	// D-pad and left stick only navigate; they cannot be assigned.
	static constexpr std::pair<const char*, Role> nav[] = {{"Up", Role::Up}, {"Down", Role::Down}, {"Left", Role::Left},
		{"Right", Role::Right}, {"LUp", Role::Up}, {"LDown", Role::Down}, {"LLeft", Role::Left}, {"LRight", Role::Right}};
	for (const auto& [pad_key, role] : nav)
	{
		if (!mapped_to(pad_key))
			continue;
		m_pressed.emplace(id, role);
		switch (role)
		{
			case Role::Up:
				moveSelection(-1);
				break;
			case Role::Down:
				moveSelection(1);
				break;
			case Role::Left:
				if (m_listening_action > ROWS_PER_COLUMN)
					moveSelection(-ROWS_PER_COLUMN);
				break;
			case Role::Right:
				m_right_hold_timer->start();
				startFade();
				break;
			default:
				break;
		}
		return;
	}

	for (u32 button = 0; button < FucButtons::NUM_BUTTONS; button++)
	{
		if (!mapped_to(FucButtons::ButtonName(button)))
			continue;
		m_pressed.emplace(id, Role::Button);
		FucButtons::Layout layout = FucButtons::GetLocal();
		FucButtons::Assign(layout, button, static_cast<u32>(m_listening_action));
		saveButtonLayout(layout);
		// On to the next action; after the last one the prompt ends.
		if (m_listening_action + 1 < static_cast<int>(FucButtons::NUM_ACTIONS))
			moveSelection(1);
		else
			stopListening();
		return;
	}

	m_pressed.emplace(id, Role::Other);
	m_bind_hint->setText(tr("%1 is not one of the PS2 buttons the game lets you assign (square, triangle, circle, cross, "
							"L1, L2, R1, R2). Press another button, or map your controller first.")
							 .arg(QString::fromStdString(binding)));
}

bool RollbackLauncher::eventFilter(QObject* watched, QEvent* event)
{
	// While listening, keys go to the prompt instead of moving the focus between buttons: arrow keys move
	// like the d-pad, Esc stops. (Keyboard input does not reach PCSX2's input manager from this window.)
	// Claim the keys first, so no application shortcut (e.g. Esc in the hidden main window) takes them.
	if (m_listening_action >= 0 && event->type() == QEvent::ShortcutOverride)
	{
		switch (static_cast<QKeyEvent*>(event)->key())
		{
			case Qt::Key_Escape:
			case Qt::Key_Up:
			case Qt::Key_Down:
			case Qt::Key_Left:
			case Qt::Key_Right:
				event->accept();
				return true;
			default:
				break;
		}
	}
	if (m_listening_action >= 0 && event->type() == QEvent::KeyPress)
	{
		switch (static_cast<QKeyEvent*>(event)->key())
		{
			case Qt::Key_Escape:
				stopListening();
				return true;
			case Qt::Key_Up:
				moveSelection(-1);
				return true;
			case Qt::Key_Down:
				moveSelection(1);
				return true;
			case Qt::Key_Left:
				if (m_listening_action > ROWS_PER_COLUMN)
					moveSelection(-ROWS_PER_COLUMN);
				return true;
			case Qt::Key_Right:
				if (m_listening_action <= ROWS_PER_COLUMN)
					moveSelection(ROWS_PER_COLUMN);
				return true;
			default:
				break;
		}
	}
	return QWidget::eventFilter(watched, event);
}

void RollbackLauncher::hideEvent(QHideEvent* event)
{
	stopListening();
	QWidget::hideEvent(event);
	updateRoomRefresh();
}

void RollbackLauncher::showEvent(QShowEvent* event)
{
	QWidget::showEvent(event);
	updateRoomRefresh();
	if (m_room_refresh->isActive())
		refreshRooms();
}

void RollbackLauncher::applyWindowSize()
{
	// Window mode: the game window gets the chosen size in screen pixels, or the largest 4:3 size that fits
	// the screen's work area (minus room for the title bar).
	if (m_window_size.isEmpty())
		return;
	int w = m_window_size.width();
	int h = m_window_size.height();
	if (const QScreen* screen = this->screen())
	{
		const QRect area = screen->availableGeometry();
		const qreal dpr = screen->devicePixelRatio();
		const int max_w = static_cast<int>(area.width() * dpr);
		const int max_h = static_cast<int>((area.height() - 40) * dpr);
		if (w > max_w || h > max_h)
		{
			h = std::min(max_h, max_w * 3 / 4);
			w = h * 4 / 3;
		}
	}
	emit g_emu_thread->onResizeRenderWindowRequested(w, h);
}

int RollbackLauncher::selectedRollback() const
{
	const int v = m_rollback_box->currentData().toInt();
	return (v >= 1) ? v : DEFAULT_ROLLBACK;
}

int RollbackLauncher::selectedDelay() const
{
	const int v = (m_delay_box->currentIndex() >= 0) ? m_delay_box->currentData().toInt() : -1;
	return (v >= 0) ? v : DEFAULT_DELAY;
}

RollbackLauncher::~RollbackLauncher() = default;

bool RollbackLauncher::refreshStatus()
{
	// BIOS: only the required one (REQUIRED_BIOS_MD5). The configured file if it is that BIOS, otherwise the
	// first file in the BIOS folder that is.
	m_bios_file.clear();
	const std::string configured = Host::GetBaseStringSettingValue("Filenames", "BIOS", "");
	if (!configured.empty() && IsRequiredBios(Path::Combine(EmuFolders::Bios, configured)))
		m_bios_file = configured;
	std::string other_bios; // description of a PS2 BIOS that is not the required one
	if (m_bios_file.empty())
	{
		FileSystem::FindResultsArray files;
		FileSystem::FindFiles(EmuFolders::Bios.c_str(), "*", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_SORT_BY_NAME, &files);
		for (const FILESYSTEM_FIND_DATA& fd : files)
		{
			if (fd.Size != BIOS_SIZE)
				continue;
			if (IsRequiredBios(fd.FileName))
			{
				m_bios_file = std::string(Path::GetFileName(fd.FileName));
				break;
			}
			u32 version, region;
			std::string description, zone;
			if (other_bios.empty() && IsBIOS(fd.FileName.c_str(), version, description, region, zone))
				other_bios = description;
		}
	}

	if (m_bios_file.empty())
	{
		// Region and version of the other BIOS only: "USA v02.00(14/06/2004)" -> "USA v02.00".
		QString other = QString::fromStdString(other_bios);
		other = other.left(other.indexOf(QLatin1Char('('))).trimmed();
		m_bios_status->setText(QStringLiteral("<span style='color:#ff6b6b'>&#9679;</span> ") +
							   (other_bios.empty() ? tr("BIOS missing - needs Japan v1.00") :
													 tr("BIOS %1 not supported - needs Japan v1.00").arg(other.toHtmlEscaped())));
		m_bios_status->setToolTip(tr("Mawarunco runs only with the PS2 BIOS %1. All players must use the same BIOS: another "
									 "BIOS version makes online games desync.")
									  .arg(QLatin1String(REQUIRED_BIOS_TEXT)));
	}
	else
	{
		m_bios_status->setText(QStringLiteral("<span style='color:#6fd08c'>&#9679;</span> BIOS %1").arg(QLatin1String(REQUIRED_BIOS_TEXT)));
		m_bios_status->setToolTip(QString::fromStdString(m_bios_file));
	}

	// Game: the chosen disc image ([Launcher] GamePath, set by the installer or "Browse..."), otherwise the
	// first disc image in the "game" folder of the data folder (next to the emulator in the Windows package).
	m_game_path.clear();
	if (const std::string chosen = Host::GetBaseStringSettingValue(SECTION, "GamePath", "");
		!chosen.empty() && FileSystem::FileExists(chosen.c_str()))
	{
		m_game_path = chosen;
	}
	const std::string game_dir = Path::Combine(EmuFolders::DataRoot, "game");
	FileSystem::FindResultsArray files;
	FileSystem::FindFiles(game_dir.c_str(), "*",
		FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_RECURSIVE | FILESYSTEM_FIND_SORT_BY_NAME, &files);
	static constexpr std::array<const char*, 5> extensions = {".iso", ".chd", ".cso", ".zso", ".cue"};
	for (const FILESYSTEM_FIND_DATA& fd : files)
	{
		if (!m_game_path.empty())
			break;
		for (const char* ext : extensions)
		{
			if (StringUtil::EndsWithNoCase(fd.FileName, ext))
			{
				m_game_path = fd.FileName;
				break;
			}
		}
		if (!m_game_path.empty())
			break;
	}
	m_game_status->setText(m_game_path.empty() ?
							   QStringLiteral("<span style='color:#ff6b6b'>&#9679;</span> ") +
								   tr("Game missing - choose your disc image") :
							   QStringLiteral("<span style='color:#6fd08c'>&#9679;</span> ") + tr("Game %1")
								   .arg(QString::fromStdString(std::string(Path::GetFileName(m_game_path))).toHtmlEscaped()));

	return !m_bios_file.empty() && !m_game_path.empty();
}

void RollbackLauncher::importInstallerChoices()
{
	// The installer leaves the player's choices in inis\launcher-setup.txt (UTF-8, "key=value" lines;
	// Inno Setup cannot write the UTF-8 settings file itself). Taken over once, then deleted.
	QFile file(QString::fromStdString(Path::Combine(EmuFolders::Settings, "launcher-setup.txt")));
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return;
	const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
	file.close();
	for (QString line : lines)
	{
		line = line.trimmed();
		if (line.startsWith(QChar(0xFEFF)))
			line.remove(0, 1);
		const qsizetype eq = line.indexOf(QLatin1Char('='));
		if (eq <= 0)
			continue;
		const QString key = line.left(eq).trimmed();
		const QByteArray value = line.mid(eq + 1).trimmed().toUtf8();
		if (key == QLatin1String("GamePath") && !value.isEmpty())
			Host::SetBaseStringSettingValue(SECTION, "GamePath", value.constData());
		else if (key == QLatin1String("BIOS") && !value.isEmpty())
			Host::SetBaseStringSettingValue("Filenames", "BIOS", value.constData());
	}
	Host::CommitBaseSettingChanges();
	file.remove();
}

void RollbackLauncher::onBrowseBios()
{
	const QString file = QFileDialog::getOpenFileName(this, tr("Choose your PS2 BIOS"), QString(),
		tr("PS2 BIOS (*.bin *.rom *.rom0);;All files (*.*)"));
	if (file.isEmpty())
		return;
	const std::string path = QDir::toNativeSeparators(file).toStdString();
	u32 version, region;
	std::string description, zone;
	if (!IsBIOS(path.c_str(), version, description, region, zone))
	{
		QMessageBox::warning(this, windowTitle(), tr("This file is not a PS2 BIOS."));
		return;
	}
	if (!IsRequiredBios(path))
	{
		QMessageBox::warning(this, windowTitle(),
			tr("This BIOS (%1) is not supported.\n\nMawarunco needs the PS2 BIOS %2. All players must use the same "
			   "BIOS: another BIOS version makes online games desync.")
				.arg(QString::fromStdString(description), QLatin1String(REQUIRED_BIOS_TEXT)));
		return;
	}
	// Copied next to the emulator, so the setup keeps working when the original file moves.
	const std::string name(Path::GetFileName(path));
	const std::string target = Path::Combine(EmuFolders::Bios, name);
	FileSystem::EnsureDirectoryExists(EmuFolders::Bios.c_str(), false);
	if (path != target && !FileSystem::CopyFilePath(path.c_str(), target.c_str(), true))
	{
		QMessageBox::warning(this, windowTitle(), tr("Could not copy the BIOS into the \"bios\" folder."));
		return;
	}
	Host::SetBaseStringSettingValue("Filenames", "BIOS", name.c_str());
	Host::CommitBaseSettingChanges();
	refreshStatus();
}

void RollbackLauncher::onBrowseGame()
{
	const QString file = QFileDialog::getOpenFileName(this, tr("Choose your disc image of Fate/unlimited codes"),
		QString(), tr("Disc images (*.iso *.chd *.cso *.zso *.cue);;All files (*.*)"));
	if (file.isEmpty())
		return;
	Host::SetBaseStringSettingValue(SECTION, "GamePath", QDir::toNativeSeparators(file).toUtf8().constData());
	Host::CommitBaseSettingChanges();
	refreshStatus();
}

void RollbackLauncher::showAgain()
{
	// New portraits may have been taken (Generate thumbnails, or a challenge's mission select screen).
	m_making_portraits = false;
	ChallengeEditor::ClearPortraits();
	for (int i = 0; i < m_challenge_list->topLevelItemCount(); i++)
	{
		QTreeWidgetItem* item = m_challenge_list->topLevelItem(i);
		item->setIcon(0, QIcon(ChallengeEditor::Portrait(item->text(0).toStdString(), 28)));
	}
	// The game has ended (or did not start): an own room is no longer open.
	closeOwnRoom();
	refreshStatus();
	for (QPushButton* b : {m_host_button, m_practice_button, m_create_room_button})
		b->setEnabled(true);
	updateDirectButtons();
	onChallengeSelected();
	updateListButtons();
	show();
	raise();
	activateWindow();
}

void RollbackLauncher::closeEvent(QCloseEvent* event)
{
	// Closing the launcher closes the program; take an own room off the list first (the lobby would drop it
	// after 30 seconds anyway).
	if (!m_room_id.isEmpty())
	{
		closeOwnRoom();
		m_lobby->flush();
	}
	event->accept();
	g_main_window->requestExit(false);
}

void RollbackLauncher::updateRoomRefresh()
{
	const bool shown = isVisible() && m_pages->currentWidget() == m_online_page;
	if (shown && !m_room_refresh->isActive())
		m_room_refresh->start();
	else if (!shown)
		m_room_refresh->stop();
}

void RollbackLauncher::updateListButtons()
{
	// JOIN for an open room, SPECTATE for a running match; neither while a game starts or an own room is open.
	const QList<QTreeWidgetItem*> selection = m_room_list->selectedItems();
	const bool idle = m_create_room_button->isEnabled();
	const bool match = !selection.isEmpty() && selection.first()->data(0, ROLE_IS_MATCH).toBool();
	m_join_room_button->setEnabled(idle && !selection.isEmpty() && !match);
	m_watch_button->setEnabled(idle && match);
}

void RollbackLauncher::updateDirectButtons()
{
	// JOIN IP / SPECTATE need an address; HOST does not. None while a game starts (HOST is off then too).
	const bool has_address = !m_host_address->text().trimmed().isEmpty();
	m_join_button->setEnabled(m_host_button->isEnabled() && has_address);
	m_watch_direct_button->setEnabled(m_host_button->isEnabled() && has_address);
}

void RollbackLauncher::refreshRooms()
{
	if (m_rooms_pending)
		return;
	m_rooms_pending = true;
	if (m_room_list->topLevelItemCount() == 0)
		m_rooms_status->setText(tr("Loading rooms ..."));
	m_lobby->listRooms([this](LobbyClient::Result<LobbyClient::RoomList> result) {
		m_rooms_pending = false;
		if (!result.value)
		{
			m_rooms_status->setText(result.error);
			return;
		}
		// One list: open rooms first (to play), then running matches (to spectate). Keep the selection.
		const QList<QTreeWidgetItem*> selection = m_room_list->selectedItems();
		const QString selected_id = selection.isEmpty() ? QString() : selection.first()->data(0, Qt::UserRole).toString();
		m_room_list->clear();
		auto add_row = [this, &selected_id](const QString& id, const QString& host, const QString& country, int delay,
						   int rollback, bool locked, const QString& players, const QString& spectators, bool match) {
			// Names are plain item text (never rich text).
			QTreeWidgetItem* item = new QTreeWidgetItem(m_room_list);
			item->setText(0, host);
			if (locked)
			{
				item->setIcon(0, QIcon::fromTheme(QStringLiteral("lock-fill")));
				item->setToolTip(0, tr("Private: needs the room code"));
			}
			item->setText(1, country.isEmpty() ? QStringLiteral("-") : country);
			if (!country.isEmpty())
				item->setToolTip(1, QLocale::territoryToString(QLocale::codeToTerritory(country)));
			item->setText(2, (delay >= 0) ? QString::number(delay) : QStringLiteral("-"));
			item->setText(3, (rollback >= 0) ? QString::number(rollback) : QStringLiteral("-"));
			item->setText(4, players);
			item->setText(5, spectators);
			item->setData(0, Qt::UserRole, id);
			item->setData(0, Qt::UserRole + 1, locked);
			item->setData(0, ROLE_IS_MATCH, match);
			for (int column = 1; column < 6; column++)
				item->setTextAlignment(column, Qt::AlignCenter);
			if (match)
			{
				// Running: dimmer than the open rooms, which are what most players look for.
				for (int column = 0; column < 6; column++)
					item->setForeground(column, QColor(0xb8, 0xae, 0x9f));
			}
			if (id == selected_id)
				item->setSelected(true);
			return item;
		};
		for (const LobbyClient::Room& room : result.value->rooms)
		{
			QTreeWidgetItem* item = add_row(room.id, room.host, room.country, room.delay, room.rollback, room.locked,
				QStringLiteral("1 / 2"), QStringLiteral("-"), false);
			item->setToolTip(4, tr("Waiting for a player for %1").arg((room.age_seconds < 60) ?
				tr("%1 s").arg(room.age_seconds) : tr("%1 min").arg(room.age_seconds / 60)));
		}
		for (const LobbyClient::Match& match : result.value->matches)
		{
			QTreeWidgetItem* item = add_row(match.id,
				match.guest.isEmpty() ? match.host : tr("%1  vs  %2").arg(match.host, match.guest), match.country,
				match.delay, match.rollback, match.locked, QStringLiteral("2 / 2"),
				QStringLiteral("%1 / 4").arg(match.spectators), true);
			item->setData(0, ROLE_SPECTATORS, match.spectators);
			item->setToolTip(4, tr("Running for %1").arg((match.age_seconds < 60) ?
				tr("%1 s").arg(match.age_seconds) : tr("%1 min").arg(match.age_seconds / 60)));
		}

		// Numbers only (no names), so rich text is safe here.
		m_online_count->setText(QStringLiteral("<span style='color:#6fd08c'>&#9679;</span> ") +
			((result.value->online == 1) ? tr("1 player online") : tr("%1 players online").arg(result.value->online)));
		const int count = static_cast<int>(result.value->rooms.size());
		QString text = (count == 0) ? tr("No open rooms. Create one, or wait for others.") : ((count == 1) ? tr("1 open room.") : tr("%1 open rooms.").arg(count));
		if (result.value->playing > 0)
			text += QLatin1Char(' ') + ((result.value->playing == 1) ? tr("1 match running.") : tr("%1 matches running.").arg(result.value->playing));
		m_rooms_status->setText(text);
		updateListButtons();
	});
}

std::string RollbackLauncher::lobbyName()
{
	std::string name = FucNames::Sanitize(m_player_name->text().toStdString());
	if (name.empty() && editPlayerProfile())
		name = FucNames::Sanitize(m_player_name->text().toStdString());
	return name;
}

void RollbackLauncher::onCreateRoomClicked()
{
	if (QtHost::IsVMValid() || !m_room_id.isEmpty() || !m_create_room_button->isEnabled())
		return;
	if (!refreshStatus())
	{
		QMessageBox::warning(this, windowTitle(), tr("BIOS or game missing or not supported (see below)."));
		return;
	}
	const std::string name = lobbyName();
	if (name.empty())
		return;
	const std::string code; // rooms are open to everyone (the lobby still knows codes)
	const int port = Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT);
	const int delay = selectedDelay();
	const int rollback = selectedRollback();
	m_create_room_button->setEnabled(false);
	m_join_room_button->setEnabled(false);
	m_rooms_status->setText(tr("Creating the room ..."));
	// The room must carry the public port from the start: a joiner gets the port once, and routers that
	// change the port (carrier-grade NAT) drop packets to the local one. The game reports the port again
	// with the heartbeat once it runs, but a joiner in the first seconds would be too early for that.
	probePublicPort(port, [this, name, code, port, delay, rollback](int public_port) {
	const int room_port = (public_port >= 1024 && public_port <= 65535) ? public_port : port;
	m_lobby->createRoom(name, m_country->currentData().toString().toStdString(), delay, rollback, room_port, code,
		[this, port, delay, rollback](LobbyClient::Result<LobbyClient::CreatedRoom> result) {
			if (!result.value)
			{
				m_create_room_button->setEnabled(true);
				updateListButtons();
				m_rooms_status->setText(result.error);
				QMessageBox::warning(this, windowTitle(), tr("Could not create the room: %1").arg(result.error));
				return;
			}
			m_room_id = result.value->id;
			m_room_token = result.value->token;
			m_room_guest.clear();
			m_room_heartbeat->start();
			// Same as HOST in the direct tab: wait for the joiner on the port.
			if (!boot(fmt::format("host={},delay={},rollback={},boot", port, delay, rollback), nullptr))
			{
				closeOwnRoom();
				m_create_room_button->setEnabled(true);
				updateListButtons();
			}
		});
	});
}

void RollbackLauncher::sendHeartbeat()
{
	if (m_room_id.isEmpty())
	{
		m_room_heartbeat->stop();
		return;
	}
	const int spectators = Netplay::IsConnected() ? static_cast<int>(Netplay::SpectatorCount()) : -1;
	// Waiting: often, so the host learns quickly where a joiner comes from (hole punching). Playing: rarely.
	// Spectators may come any time; 5 s in a match keeps their wait short (they wait up to 30 s).
	m_room_heartbeat->setInterval(Netplay::IsConnected() ? 5000 : 3000);
	m_lobby->heartbeat(m_room_id, m_room_token, spectators, Netplay::GetPublicPort(), [this, id = m_room_id](LobbyClient::Result<LobbyClient::Heartbeat> result) {
		if (id != m_room_id)
			return; // answer for a room that is already closed
		if (!result.value)
		{
			// Keep trying; the lobby drops the room after 30 s without heartbeat.
			Console.Warning(fmt::format("Lobby: heartbeat failed: {}", result.error.toStdString()));
			return;
		}
		if (result.value->playing && !result.value->guest_address.empty() && !Netplay::IsConnected())
			Netplay::SetPunchTarget(fmt::format("{}:{}", result.value->guest_address, result.value->guest_port));
		if (Netplay::IsConnected())
		{
			for (const auto& [address, port] : result.value->watchers)
				Netplay::AddSpectatorPunch(fmt::format("{}:{}", address, port));
		}
		if (result.value->playing && !result.value->guest.isEmpty() && result.value->guest != m_room_guest)
		{
			m_room_guest = result.value->guest;
			m_guest_wait.start();
			Host::AddIconOSDMessage("LobbyGuest", ICON_FA_NETWORK_WIRED,
				fmt::format("Lobby: {} is joining your room.", m_room_guest.toStdString()), Host::OSD_INFO_DURATION);
		}
		else if (result.value->playing && !m_room_guest.isEmpty() && !Netplay::IsConnected() &&
				 m_guest_wait.isValid() && m_guest_wait.elapsed() > 40000)
		{
			// The joiner took the room but never connected (gave up, blocked, or just took it): list the
			// room again, so the host is not stuck with a room nobody can join.
			Host::AddIconOSDMessage("LobbyGuest", ICON_FA_NETWORK_WIRED,
				fmt::format("Lobby: {} did not connect. Your room is open again.", m_room_guest.toStdString()),
				Host::OSD_INFO_DURATION);
			m_lobby->reopenRoom(m_room_id, m_room_token);
			Netplay::SetPunchTarget({});
			m_room_guest.clear();
			m_guest_wait.invalidate();
		}
	});
}

void RollbackLauncher::closeOwnRoom()
{
	m_room_heartbeat->stop();
	Netplay::SetPunchTarget({});
	if (m_room_id.isEmpty())
		return;
	m_lobby->closeRoom(m_room_id, m_room_token);
	m_room_id.clear();
	m_room_token.clear();
	m_room_guest.clear();
	m_guest_wait.invalidate();
}

void RollbackLauncher::onJoinRoomClicked()
{
	if (QtHost::IsVMValid() || !m_room_id.isEmpty() || m_room_list->selectedItems().isEmpty() ||
		m_room_list->selectedItems().first()->data(0, ROLE_IS_MATCH).toBool() || !m_create_room_button->isEnabled())
	{
		return;
	}
	if (!refreshStatus())
	{
		QMessageBox::warning(this, windowTitle(), tr("BIOS or game missing or not supported (see below)."));
		return;
	}
	const std::string name = lobbyName();
	if (name.empty())
		return;
	const QTreeWidgetItem* item = m_room_list->selectedItems().first();
	const QString id = item->data(0, Qt::UserRole).toString();
	std::string code;
	if (item->data(0, Qt::UserRole + 1).toBool())
	{
		bool ok = false;
		const QString entered = QInputDialog::getText(this, windowTitle(), tr("Room code for the room of %1:").arg(item->text(0)),
			QLineEdit::Normal, QString(), &ok).trimmed();
		if (!ok)
			return;
		static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9]{4,16}$"));
		if (!valid.match(entered).hasMatch())
		{
			QMessageBox::information(this, windowTitle(), tr("A room code has 4 to 16 letters or digits."));
			return;
		}
		code = entered.toStdString();
	}
	m_create_room_button->setEnabled(false);
	m_join_room_button->setEnabled(false);
	m_rooms_status->setText(tr("Joining ..."));
	const int local_port = Netplay::PickJoinPort(Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT));
	probePublicPort(local_port, [this, id, name, code, local_port](int public_port) {
	m_lobby->joinRoom(id, name, code, public_port, [this, local_port](LobbyClient::Result<LobbyClient::JoinInfo> result) {
		if (!result.value)
		{
			m_create_room_button->setEnabled(true);
			updateListButtons();
			m_rooms_status->setText(result.error);
			QMessageBox::warning(this, windowTitle(), tr("Could not join the room: %1").arg(result.error));
			refreshRooms();
			return;
		}
		// Same as JOIN IP in the direct connect row, with the address from the lobby (not shown, not stored).
		const LobbyClient::JoinInfo& info = *result.value;
		const std::string port_option = (local_port > 0) ? fmt::format(",port={}", local_port) : std::string();
		if (!boot(fmt::format("join={}:{}{},delay={},rollback={},boot", info.address, info.port, port_option, info.delay,
					  info.rollback),
				nullptr))
		{
			m_create_room_button->setEnabled(true);
			updateListButtons();
		}
	});
	});
}

void RollbackLauncher::onWatchMatchClicked()
{
	if (QtHost::IsVMValid() || !m_room_id.isEmpty() || m_room_list->selectedItems().isEmpty() ||
		!m_room_list->selectedItems().first()->data(0, ROLE_IS_MATCH).toBool() || !m_create_room_button->isEnabled())
	{
		return;
	}
	if (!refreshStatus())
	{
		QMessageBox::warning(this, windowTitle(), tr("BIOS or game missing or not supported (see below)."));
		return;
	}
	const QTreeWidgetItem* item = m_room_list->selectedItems().first();
	if (item->data(0, ROLE_SPECTATORS).toInt() >= 4)
	{
		QMessageBox::information(this, windowTitle(), tr("Four spectators already watch this match."));
		return;
	}
	const QString id = item->data(0, Qt::UserRole).toString();
	std::string code;
	if (item->data(0, Qt::UserRole + 1).toBool())
	{
		bool ok = false;
		const QString entered = QInputDialog::getText(this, windowTitle(), tr("Room code of %1:").arg(item->text(0)),
			QLineEdit::Normal, QString(), &ok).trimmed();
		if (!ok)
			return;
		static const QRegularExpression valid(QStringLiteral("^[A-Za-z0-9]{4,16}$"));
		if (!valid.match(entered).hasMatch())
		{
			QMessageBox::information(this, windowTitle(), tr("A room code has 4 to 16 letters or digits."));
			return;
		}
		code = entered.toStdString();
	}
	m_watch_button->setEnabled(false);
	m_rooms_status->setText(tr("Connecting as a spectator ..."));
	const int local_port = Netplay::PickJoinPort(Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT));
	probePublicPort(local_port, [this, id, code, local_port](int public_port) {
	m_lobby->watchRoom(id, code, public_port, [this, local_port](LobbyClient::Result<LobbyClient::WatchInfo> result) {
		if (!result.value)
		{
			updateListButtons();
			m_rooms_status->setText(result.error);
			QMessageBox::warning(this, windowTitle(), tr("Could not watch the match: %1").arg(result.error));
			refreshRooms();
			return;
		}
		// The address from the lobby is not shown or stored.
		const LobbyClient::WatchInfo& info = *result.value;
		const std::string port_option = (local_port > 0) ? fmt::format(",port={}", local_port) : std::string();
		if (!boot(fmt::format("spectate={}:{}{},boot", info.address, info.port, port_option), nullptr))
			updateListButtons();
	});
	});
}

void RollbackLauncher::probePublicPort(int local_port, std::function<void(int)> then)
{
	// The lobby passes this port to the host, which punches towards it: it must be the public one. Routers
	// with carrier-grade NAT (common with cable and fibre) change the port, so ask STUN servers on a worker
	// thread (DNS and the answers take a moment). Without an answer the local port is the best guess.
	QPointer<RollbackLauncher> self(this);
	std::thread([self, local_port, then = std::move(then)]() mutable {
		bool symmetric = false;
		const int public_port = (local_port > 0) ? Netplay::ProbePublicPort(local_port, &symmetric) : 0;
		QMetaObject::invokeMethod(qApp, [self, local_port, public_port, symmetric, then = std::move(then)]() {
			if (!self)
				return;
			if (public_port > 0)
			{
				Console.WriteLn(fmt::format("Lobby: STUN: local UDP port {} is public port {}{}", local_port, public_port,
					symmetric ? " (the router picks a new port per destination: symmetric NAT)" :
					(public_port == local_port) ? " (the router keeps the port)" : " (the router changes the port)"));
			}
			else
			{
				Console.Warning(fmt::format("Lobby: STUN: no answer for local UDP port {}, using it as is", local_port));
			}
			then((public_port > 0) ? public_port : local_port);
		}, Qt::QueuedConnection);
	}).detach();
}

void RollbackLauncher::onWatchDirectClicked()
{
	std::string address = m_host_address->text().trimmed().toStdString();
	static const QRegularExpression valid(QStringLiteral("^[0-9A-Fa-f.:\\[\\]]+$"));
	if (address.empty() || !valid.match(QString::fromStdString(address)).hasMatch())
	{
		QMessageBox::warning(this, windowTitle(), tr("Please enter the host's IP address, e.g. 203.0.113.5"));
		m_host_address->setFocus();
		return;
	}
	const bool ipv6 = address.starts_with('[');
	const bool has_port = ipv6 ? (address.find("]:") != std::string::npos) : (address.find(':') != std::string::npos);
	if (!has_port)
		address += fmt::format(":{}", Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT));
	boot(fmt::format("spectate={},boot", address), nullptr);
}

void RollbackLauncher::onHostClicked()
{
	const int port = Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT);
	boot(fmt::format("host={},delay={},rollback={},boot", port, selectedDelay(), selectedRollback()),
		nullptr);
}

void RollbackLauncher::onJoinClicked()
{
	std::string address = m_host_address->text().trimmed().toStdString();
	// Only an IP address (IPv4 or [IPv6]) with an optional port.
	static const QRegularExpression valid(QStringLiteral("^[0-9A-Fa-f.:\\[\\]]+$"));
	if (address.empty() || !valid.match(QString::fromStdString(address)).hasMatch())
	{
		QMessageBox::warning(this, windowTitle(), tr("Please enter the host's IP address, e.g. 203.0.113.5"));
		m_host_address->setFocus();
		return;
	}
	const bool ipv6 = address.starts_with('[');
	const bool has_port = ipv6 ? (address.find("]:") != std::string::npos) : (address.find(':') != std::string::npos);
	if (!has_port)
		address += fmt::format(":{}", Host::GetBaseIntSettingValue(SECTION, "Port", DEFAULT_PORT));

	boot(fmt::format("join={},delay={},rollback={},boot", address, selectedDelay(), selectedRollback()),
		nullptr);
}

void RollbackLauncher::onPracticeClicked()
{
	boot(std::string(), "practice");
}

void RollbackLauncher::onKeyConfigClicked()
{
	g_main_window->openControllerSettings();
}

bool RollbackLauncher::boot(const std::string& netplay_spec, const char* shortcut)
{
	if (!refreshStatus())
	{
		QMessageBox::warning(this, windowTitle(), tr("BIOS or game missing or not supported (see below)."));
		return false;
	}
	if (QtHost::IsVMValid())
		return false;

	// Remembered for the next start.
	Host::SetBaseIntSettingValue(SECTION, "Delay", selectedDelay());
	Host::SetBaseIntSettingValue(SECTION, "Rollback", selectedRollback());
	Host::SetBaseStringSettingValue(SECTION, "HostAddress", m_host_address->text().trimmed().toUtf8().constData());
	const std::string name = FucNames::Sanitize(m_player_name->text().toStdString());
	Host::SetBaseStringSettingValue(SECTION, "PlayerName", name.c_str());
	FucNames::SetLocal(name);

	// Everything the modes rely on: the found BIOS, a DualShock 2 on both ports (netplay injects both),
	// the game in its own window while the launcher is hidden.
	Host::SetBaseStringSettingValue("Filenames", "BIOS", m_bios_file.c_str());
	Host::SetBaseStringSettingValue("Pad1", "Type", "DualShock2");
	Host::SetBaseStringSettingValue("Pad2", "Type", "DualShock2");
	// Display: 4:3, internal resolution for the chosen height, window or fullscreen.
	const auto [res_w, res_h] = RESOLUTIONS[static_cast<size_t>(m_resolution->currentData().toInt())];
	const bool fullscreen = m_mode_fullscreen->isChecked();
	Host::SetBaseStringSettingValue("EmuCore/GS", "AspectRatio", "4:3");
	Host::SetBaseFloatSettingValue("EmuCore/GS", "upscale_multiplier", static_cast<float>(UpscaleForHeight(res_h)));
	Host::SetBaseBoolSettingValue("UI", "StartFullscreen", fullscreen);
	m_window_size = fullscreen ? QSize() : QSize(res_w, res_h);
	Host::SetBaseBoolSettingValue("UI", "RenderToSeparateWindow", true);
	Host::SetBaseBoolSettingValue("UI", "HideMainWindowWhenRunning", true);
	Host::CommitBaseSettingChanges();
	g_emu_thread->applySettings();

	Error error;
	const std::string spec = (!netplay_spec.empty() && m_show_ping->isChecked()) ? netplay_spec + ",ping" : netplay_spec;
	if (!spec.empty() && !Netplay::SetLaunchOptions(spec, &error))
	{
		QMessageBox::critical(this, windowTitle(), QString::fromStdString(error.GetDescription()));
		return false;
	}
	const char* script = shortcut ? shortcut : "vs2p";
	if (netplay_spec.empty() && !BootShortcut::Request(script, &error))
	{
		QMessageBox::critical(this, windowTitle(), QString::fromStdString(error.GetDescription()));
		return false;
	}

	// Stays visible until the game runs (onVMStarted hides it). If the boot fails, the buttons come back.
	for (QPushButton* b : {m_host_button, m_join_button, m_watch_direct_button, m_practice_button, m_create_room_button,
			 m_join_room_button, m_watch_button, m_challenge_start})
		b->setEnabled(false);
	QTimer::singleShot(15000, this, [this]() {
		if (!QtHost::IsVMValid() && isVisible())
			showAgain();
	});

	auto params = std::make_shared<VMBootParameters>();
	params->filename = m_game_path;
	params->fullscreen = fullscreen;
	g_emu_thread->startVM(std::move(params));
	return true;
}

#include "moc_RollbackLauncher.cpp"
