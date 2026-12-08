// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "LauncherUpdate.h"

#include "pcsx2/Input/InputManager.h"
#include "pcsx2/Rollback/Challenges.h"
#include "pcsx2/Rollback/FucButtons.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QPointer>
#include <QtCore/QSize>
#include <QtGui/QFont>
#include <QtWidgets/QWidget>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <string>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QStackedWidget;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QPropertyAnimation;
class QTreeWidget;
class LobbyClient;
class ChallengeEditor;

// Rollback fork: start window for players of the Fate/unlimited codes package. Replaces the PCSX2 main
// window while no game runs ([UI] RollbackLauncher = true): netplay (direct IP or rooms on the lobby server),
// practice, and the game's button config (kept per player, written into the game) plus controller mapping. The game boots from the player's own disc image in the "game" folder with the
// BIOS from the "bios" folder, straight into the chosen mode (boot shortcut).
//
// All texts are English and go through tr(), so translations can be added later.
class RollbackLauncher final : public QWidget
{
	Q_OBJECT

public:
	RollbackLauncher();
	~RollbackLauncher();

	/// True when the settings ask for the launcher instead of the main window.
	static bool IsEnabled();

	/// Shows the launcher again (after a game ended) and refreshes the BIOS/game status.
	void showAgain();

protected:
	void closeEvent(QCloseEvent* event) override;
	void hideEvent(QHideEvent* event) override;
	void showEvent(QShowEvent* event) override;
	bool eventFilter(QObject* watched, QEvent* event) override;

private Q_SLOTS:
	void onHostClicked();
	void onJoinClicked();
	void onPracticeClicked();
	void onKeyConfigClicked();
	void onBindingInput(InputBindingKey key, float value);
	void onRightHeld();
	void applyWindowSize();
	void onBrowseBios();
	void onBrowseGame();
	void refreshRooms();
	void onCreateRoomClicked();
	void onJoinRoomClicked();
	void onWatchMatchClicked();
	void onWatchDirectClicked();
	void sendHeartbeat();
	void reloadChallenges();
	void onChallengeSelected();
	void onStartChallenge();
	/// Opens the selected challenge in the editor, or a new one when none is selected.
	void openChallengeEditor();
	/// Generate thumbnails: boots the game through every character's mission select screen.
	void makePortraits();
	/// Starts a challenge in the game (challenge mode on the mission select screen); demo: plays its demo.
	void startChallenge(const Challenges::Challenge& challenge, bool demo, bool button_test = false);

private:
	/// Finds BIOS and disc image and updates the status lines. Returns true if both are there.
	bool refreshStatus();
	/// Asks STUN servers (worker thread) for the public port of the free local UDP port, then calls `then`
	/// on the UI thread with it (the local port if there is no answer).
	void probePublicPort(int local_port, std::function<void(int)> then);
	/// Saves the chosen delay and address, sets the BIOS and both controller ports, boots the game.
	/// Returns false if the boot could not be started.
	bool boot(const std::string& netplay_spec, const char* shortcut);
	/// The player's name for the lobby; asks for it (profile dialog) if there is none. Empty if cancelled.
	std::string lobbyName();
	/// Dialog for name and country (first start, or HOST / JOIN without a name). True if a name was saved.
	bool editPlayerProfile();
	/// Removes the room this player hosts from the lobby (game ended, boot failed, program closes).
	void closeOwnRoom();
	/// Update from the start window: ask GitHub for a newer release, then download and install it.
	void checkForUpdate();
	void onUpdateClicked();
	void onReportBugClicked();
	/// Starts or stops the room list refresh (only while the rooms tab is shown).
	void updateRoomRefresh();
	/// JOIN / SPECTATE follow the selected entry of the room list.
	void updateListButtons();
	/// JOIN IP / SPECTATE (direct) are only enabled with an address in the IP field.
	void updateDirectButtons();
	int selectedDelay() const;
	int selectedRollback() const;
	/// Takes over the BIOS and disc image chosen in the installer (inis\launcher-setup.txt).
	void importInstallerChoices();
	/// Shows the local in-game button layout in the action rows.
	void loadButtonLayout();
	void saveButtonLayout(const FucButtons::Layout& layout);
	/// Waits for a controller button for the action (button config page).
	void startListening(u32 action);
	void stopListening();
	/// Moves the selection by a number of rows (keeps listening).
	void moveSelection(int delta);
	/// Fades the selected glyph out while right is held (hold to clear).
	void startFade();
	void stopFade();

	QLabel* m_bios_status = nullptr;
	QLabel* m_game_status = nullptr;
	QStackedWidget* m_pages = nullptr;
	QComboBox* m_delay_box = nullptr;    // data = delay in frames (the host decides)
	QComboBox* m_rollback_box = nullptr; // data = rollback depth in frames (the host decides)
	QLineEdit* m_host_address = nullptr;
	// Settings page: player profile and display.
	QLineEdit* m_player_name = nullptr;
	QComboBox* m_country = nullptr; // shown with an own room; data = ISO code, empty = not shown
	QComboBox* m_resolution = nullptr;
	QPushButton* m_mode_window = nullptr;
	QPushButton* m_mode_fullscreen = nullptr;
	QLabel* m_display_info = nullptr;
	QSize m_window_size; // game window size for the running game, empty = fullscreen
	QPushButton* m_host_button = nullptr;
	QPushButton* m_join_button = nullptr;
	QPushButton* m_practice_button = nullptr;
	// Online page: direct IP or rooms.
	QWidget* m_online_page = nullptr;
	QLabel* m_online_count = nullptr; // players online, from the lobby
	QCheckBox* m_show_ping = nullptr;
	QTreeWidget* m_room_list = nullptr; // open rooms and running matches
	QLabel* m_rooms_status = nullptr;
	QPushButton* m_create_room_button = nullptr;
	QPushButton* m_join_room_button = nullptr;    // PLAY: join the selected open room
	QPushButton* m_watch_button = nullptr;        // SPECTATE: watch the selected running match
	QPushButton* m_watch_direct_button = nullptr; // watch the match of the typed-in host address
	LobbyClient* m_lobby = nullptr;
	std::unique_ptr<LauncherUpdate> m_update;
	std::optional<LauncherUpdate::Release> m_release; // newer release found by the update check
	QPushButton* m_update_button = nullptr;           // next to the version, shown when there is one
	QTimer* m_room_refresh = nullptr;   // room list, every few seconds while shown
	QTimer* m_room_heartbeat = nullptr; // keeps the own room listed
	bool m_rooms_pending = false;
	QString m_room_id;    // room this player hosts, empty = none
	QString m_room_token; // proves to the lobby that the room is ours
	QString m_room_guest; // joiner announced by the lobby (shown once)
	// Challenges page: custom combo missions from the challenges folder.
	QTreeWidget* m_challenge_list = nullptr;
	QLabel* m_challenge_info = nullptr;
	QLabel* m_challenge_portrait = nullptr;
	QCheckBox* m_motion_notation = nullptr; // settings: motion notation for challenges
	QPushButton* m_portraits_button = nullptr;
	bool m_making_portraits = false; // the game runs the portrait script (Generate thumbnails)
	QLabel* m_challenge_errors = nullptr;
	QPushButton* m_challenge_start = nullptr;
	QPushButton* m_challenge_edit = nullptr;
	QPushButton* m_challenge_demo = nullptr;
	ChallengeEditor* m_challenge_editor = nullptr;
	std::vector<Challenges::Challenge> m_challenges;
	QElapsedTimer m_guest_wait; // since the joiner was announced; reopen the room if they never connect
	// Button config page: one row per action (index = action, 0 unused) with the glyph of its button.
	std::array<QPushButton*, FucButtons::NUM_ACTIONS> m_action_rows = {};
	std::array<QLabel*, FucButtons::NUM_ACTIONS> m_action_glyphs = {};
	QLabel* m_bind_hint = nullptr;
	QFont m_glyph_font;
	int m_listening_action = -1; // action waiting for a button, -1 = none
	static constexpr int ROWS_PER_COLUMN = 10;
	// Inputs held down while listening and what they did (a held input does not act again).
	enum class Role
	{
		Button,
		Up,
		Down,
		Left,
		Right,
		Other,
	};
	std::unordered_map<u64, Role> m_pressed;
	QTimer* m_right_hold_timer = nullptr; // holding right for a second clears the selected action
	QPointer<QPropertyAnimation> m_fade;
	QPointer<QLabel> m_fading_glyph;

	std::string m_bios_file;  // file name in the BIOS folder
	std::string m_game_path;  // full path of the disc image
};
