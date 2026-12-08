// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <string>
#include <string_view>
#include <vector>

class Error;

// Rollback fork: custom "Combination" missions for Fate/unlimited codes ("challenges").
//
// Challenges are read from YAML files in the "challenges" folder next to the program:
//
//   version: 1
//   characters:
//     Rin:
//       - name: Basic BnB
//         description: optional text
//         difficulty: 1          # optional, 1-5
//         steps:
//           - input: 5B          # numpad notation shown on the combo bar
//             id: 145            # move ID the game checks (optional for known moves)
//           - input: jc          # extra notation, shown but not checked: jc (jump cancel), djc (double jump
//                                # cancel), sj (super jump), ff (fast fall), tkc (tiger knee cancel), r (reflect / cancel),
//                                # abc (activation); dimmed when the next hit lands
//
// A file may instead hold a flat list, each entry naming its character (recorded.yaml uses this form):
//
//   version: 1
//   challenges:
//     - character: Saber
//       name: My combo
//       steps: [...]
//
// Recording: the last entry of the mission select list ("Record a new challenge") starts the combination
// mission with a step that never matches. Every combo of 2+ hits is appended to recorded.yaml with the move
// IDs from the hit history and the notation guessed from the inputs (button press, motion, facing, air).
//
// A challenge runs in the character's "Combination 1" mission: a small routine in the game's step setter
// (FUN_0037c9b0) gives the mission's condition the challenge's move IDs, so the game itself checks the
// combo and shows success. The combo bar is drawn by Mawarunco over the game's own bar.
namespace Challenges
{
	static constexpr size_t MAX_STEPS = 24; // steps of a game condition
	/// Moves of a challenge. Mawarunco follows the combo itself (the game's history holds only 24); the game's
	/// combo counter stops at 999 as well.
	static constexpr size_t MAX_CHALLENGE_STEPS = 999;

	struct Step
	{
		std::string input; // numpad notation: [j.]<directions><button>, e.g. 5B, 2C, 236A, j.C
		u32 id = 0;        // move ID
		bool follow_up = false; // a follow-up of a move (moves.yaml "after"): shown as "~" before it; not saved
	};

	struct Challenge
	{
		std::string character; // canonical name, see Characters()
		std::string name;
		std::string description;
		int difficulty = 0;
		std::vector<Step> steps;
		std::string file; // file name it came from
	};

	struct Character
	{
		const char* name;
		u8 row; // character select grid
		u8 col;
		u8 id;  // the game's character number (0x51d8ec on the mission select screen)
	};

	/// Playable characters with their place on the character select grid.
	const std::vector<Character>& Characters();
	/// Canonical character name for a name or alias (case-insensitive), empty if unknown.
	std::string FindCharacter(std::string_view name);

	/// Reads all *.yaml files of the folder. Problems are added to errors (file: context: message).
	std::vector<Challenge> LoadFolder(const std::string& folder, std::vector<std::string>* errors);
	/// The challenges folder next to the program.
	std::string Folder();

	/// Move table (challenges/moves.yaml): a character's move IDs with their notation, from the move log. Used by
	/// the editor's palette and for the notation of recorded combos.
	struct MoveEntry
	{
		u32 id = 0;
		std::string input;
		std::string note;
		std::string name; // shown with the notation in the editor, e.g. "Holy Grail" (same notation, other move)
		bool unsure = false;
		/// Follow-up: the moves (IDs) it can follow, e.g. the second hit of a rekka after the first. Empty for a
		/// move of its own. Written "after: [160]" (or "after: 160").
		std::vector<u32> after;
	};
	std::vector<MoveEntry> LoadMoves(const std::string& character);
	/// True if the step is a follow-up in the move table (same ID and notation as an entry with "after").
	bool IsFollowUp(const std::vector<MoveEntry>& moves, u32 id, std::string_view input);
	/// Sets Step::follow_up from moves.yaml (LoadFolder does this).
	void MarkFollowUps(std::vector<Challenge>& challenges);

	/// Editor: saves a challenge. Built-in challenges (default.yaml, replaced by updates) and new ones go to
	/// custom.yaml; others are rewritten in their own file (comments in it are lost). original_name: the name it
	/// had when it was opened, empty for a new one. Returns the file name it went to, empty on error.
	std::string SaveChallenge(const Challenge& c, const std::string& original_file, const std::string& original_name,
		Error* error);
	/// Editor: removes a challenge from its file (not from default.yaml).
	bool DeleteChallenge(const std::string& file, const std::string& character, const std::string& name, Error* error);

	/// Demos: the inputs of a clear of a challenge from the start of the fight (challenges/demos.yaml), kept per
	/// character and move IDs. The first clear of a challenge saves one (a shorter clear replaces it).
	bool HasDemo(const Challenge& c);
	/// The challenge given to SetMode starts by itself and plays its demo: the player's input is ignored (START
	/// stops it) and the game cannot count it as cleared. UI thread, after SetMode.
	void SetDemo(bool on);
	/// Button test (editor): a step counts as soon as its move starts, hit or not, and a wrong move does not
	/// break the run; the challenge never clears. For checking that the moves are recognised. UI thread, after
	/// SetMode; ends with ClearMode.
	void SetButtonTest(bool on);

	/// Parsed notation for drawing.
	struct Notation
	{
		bool jump = false;
		std::string directions; // numpad digits without 5, e.g. "236" (up to 8: Berserker's 360 is 63214789)
		std::string buttons;    // 'A', 'B' and/or 'C' pressed together, in that order, e.g. "B" or "AB" (throw)
		/// Extra notation instead of a move: "JC" jump cancel, "DJC" double jump cancel, "SJ" super jump, "FF" fast
		/// fall (holding down in the air), "TKC" tiger knee cancel. Shown on the bar between the hits; the game
		/// cannot check it (no hit, no move ID). Written jc, djc, sj, ff, tkc, r, abc.
		std::string marker;
	};
	bool ParseInput(std::string_view input, Notation* out);
	/// True for the extra notation (jc, djc, sj, ff, tkc, r, abc): a step that is shown but not checked.
	bool IsMarker(std::string_view input);
	/// The extra notations with what they mean (for the editor).
	struct MarkerInfo
	{
		const char* input;
		const char* meaning;
	};
	const std::vector<MarkerInfo>& Markers();

	/// Character portraits: shipped as small square pictures (resources/portraits/<character>.png). Missing ones
	/// are taken from the mission select screen (the portrait is at its left) into the data folder.
	std::string ShippedPortraitFile(const std::string& character);
	std::string PortraitFile(const std::string& character);
	/// Screenshot of the mission select screen for the character on it. CPU thread, on that screen.
	void SavePortrait();
	/// Boot shortcut script that visits every character's mission select screen and saves its portrait (makes
	/// the shipped pictures: -bootshortcut with this script, then crop to resources/portraits).
	std::string PortraitScript();

	/// Boot shortcut script: main menu -> mission mode -> the character -> its mission select screen.
	std::string BootScript(const std::string& character, int menu_downs = 7);
	/// Move log: every attack press of player 1 with its inputs and the move IDs that hit, to logs/movelog.txt
	/// (any game mode, offline). Hotkey "ChallengeMoveLog" (F7); tests: boot shortcut step challenge=movelog.
	void SetMoveLog(bool on);
	void ToggleMoveLog();

	/// Challenge mode: on the mission select screen Mawarunco takes over the list (up/down choose a challenge of
	/// the current character, circle starts it in the character's "Combination 1" mission). all = every
	/// loaded challenge; start = the challenge to show first. UI thread.
	void SetMode(std::vector<Challenge> all, const Challenge& start);
	void ClearMode();

	/// Called at the input poll point (offline). CPU thread.
	void OnInputPolled();
	/// Called after a boot shortcut set the frame's input: records combos (tests). CPU thread.
	void OnScriptedFrame();
	/// True while challenge mode feeds the game's input (mission select screen).
	bool OwnsInput();

	/// Recording without challenge mode (tests): the next "Combination 1" mission of the character records combos.
	void StartRecording(const std::string& character);

	/// The challenge the next boot runs (copied). Cleared when the VM shuts down.
	void SetPending(const Challenge& challenge);
	void ClearPending();

	/// Boot shortcut step: writes the step routine and the challenge's steps into the game. CPU thread.
	bool Install();

	/// Called when the VM shuts down.
	void OnShutdown();

	/// Draws the challenge's combo bar over the game's bar while its mission runs. GS thread, ImGui frame.
	void DrawOverlay();
} // namespace Challenges
