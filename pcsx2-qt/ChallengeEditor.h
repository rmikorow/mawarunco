// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "pcsx2/Rollback/Challenges.h"

#include <QtGui/QPixmap>
#include <QtWidgets/QDialog>

#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTabWidget;

// Rollback fork: challenge editor, a window of the start window (not in the game). Pick a character, then build
// the combo from the character's measured moves (challenges/moves.yaml), one tab of buttons per kind of move:
// click a move to add it after the selected step, or drag it to a place in the combo; drag steps to reorder
// them. Saves to the challenges folder, starts the challenge in the game, or plays its demo.
class ChallengeEditor final : public QDialog
{
	Q_OBJECT

public:
	explicit ChallengeEditor(QWidget* parent);

	/// Opens an existing challenge (its file and name are kept for saving).
	void openChallenge(const Challenges::Challenge& challenge);
	/// Starts a new, empty challenge for the character.
	void newChallenge(const std::string& character);

	/// Portrait of a character (cut from its mission select screenshot, see Challenges::PortraitFile), size x
	/// size; its initials on a badge while there is none.
	static QPixmap Portrait(const std::string& character, int size);
	/// Forgets the loaded portraits (after new screenshots).
	static void ClearPortraits();
	/// Character list icons from the current portraits.
	void refreshPortraits();
	/// The notation setting may have changed in the start window's settings.
	void syncNotation();

	/// Notation for display, as the user chose (setting "ChallengePictures"): arrows or numpad notation.
	static QString InputText(const std::string& input);
	/// Numpad digits as arrows, then the button (A / B / C).
	static QString ArrowText(const std::string& input);
	/// Numpad notation (extras in brackets).
	static QString NumpadText(const std::string& input);
	static bool PictureNotation();

Q_SIGNALS:
	/// Start this challenge in the game (it does not have to be saved); button_test: see Challenges::SetButtonTest.
	void testRequested(const Challenges::Challenge& challenge, bool button_test);
	/// Play the demo of this challenge in the game.
	void demoRequested(const Challenges::Challenge& challenge);
	/// A challenge file changed.
	void challengesChanged();

private:
	void onCharacterChanged();
	void onExistingChosen();
	void fillPalette();
	void fillExisting();
	void addStep(u32 id, const std::string& input, int row = -1);
	/// A move from the palette: a move with follow-ups first asks which one (none, follow-up 1, 2, ...), then
	/// adds the move and the chosen follow-up, and asks again if that one has follow-ups too.
	void addMove(const Challenges::MoveEntry& move, QWidget* anchor);
	std::vector<const Challenges::MoveEntry*> followUps(const Challenges::MoveEntry& move) const;
	/// Adds a step after the selected one (or at the end) and selects it.
	void insertStep(u32 id, const std::string& input);
	void updatePreview();
	Challenges::Challenge current() const;
	void save();
	void remove();
	void setStatus(const QString& text, bool error = false);
	/// Undo / redo of the combo (adding, removing, moving, clearing steps).
	std::vector<Challenges::Step> comboSteps() const;
	void setComboSteps(const std::vector<Challenges::Step>& steps);
	void resetHistory();
	void undo();
	void redo();
	void removeSelectedStep();

	QComboBox* m_character = nullptr;
	QComboBox* m_existing = nullptr;
	QLineEdit* m_name = nullptr;
	QLineEdit* m_description = nullptr;
	QComboBox* m_difficulty = nullptr;
	QTabWidget* m_palette = nullptr; // one move list per kind of move
	QListWidget* m_combo = nullptr;
	QLabel* m_preview = nullptr;
	QLabel* m_status = nullptr;
	QPushButton* m_delete = nullptr;
	QPushButton* m_demo = nullptr;
	QCheckBox* m_motion = nullptr; // motion notation (arrows) instead of numpad notation

	std::vector<Challenges::Challenge> m_all; // the challenges folder, for the "open" list
	std::vector<Challenges::MoveEntry> m_moves; // the character's move table
	std::string m_original_file;              // file of the opened challenge (empty: new)
	std::string m_original_name;
	bool m_filling = false;
	std::vector<std::vector<Challenges::Step>> m_undo;
	std::vector<std::vector<Challenges::Step>> m_redo;
	std::vector<Challenges::Step> m_last_steps; // the combo after the last change (for the history)
	bool m_restoring = false;
};
