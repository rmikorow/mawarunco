// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <string>
#include <string_view>
#include <vector>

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
//           - input: 5M          # numpad notation shown on the combo bar
//             id: 145            # move ID the game checks (optional for known moves)
//
// A challenge runs in the character's "Combination 1" mission: a small routine in the game's step setter
// (FUN_0037c9b0) gives the mission's condition the challenge's move IDs, so the game itself checks the
// combo and shows success. The combo bar is drawn by Mawarunco over the game's own bar.
namespace Challenges
{
	static constexpr size_t MAX_STEPS = 24; // steps of a game condition

	struct Step
	{
		std::string input; // numpad notation: [j.]<directions><button>, e.g. 5M, 2H, 236L, j.H
		u32 id = 0;        // move ID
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
	};

	/// Playable characters with their place on the character select grid.
	const std::vector<Character>& Characters();
	/// Canonical character name for a name or alias (case-insensitive), empty if unknown.
	std::string FindCharacter(std::string_view name);

	/// Reads all *.yaml files of the folder. Problems are added to errors (file: context: message).
	std::vector<Challenge> LoadFolder(const std::string& folder, std::vector<std::string>* errors);
	/// The challenges folder next to the program.
	std::string Folder();

	/// Parsed notation for drawing.
	struct Notation
	{
		bool jump = false;
		std::string directions; // numpad digits without 5, e.g. "236"
		char button = 0;        // 'L', 'M' or 'H'
	};
	bool ParseInput(std::string_view input, Notation* out);

	/// Boot shortcut script: main menu -> mission mode -> character -> "Combination 1" -> installs the
	/// challenge (step "challenge") -> starts the mission and closes its intro text.
	std::string BootScript(const Challenge& challenge);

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
