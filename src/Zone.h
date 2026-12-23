#pragma once

// Zone classification: decides whether, in a given cell, torches are FORCED (Force),
// FORBIDDEN (Forbid), or left to the game's vanilla behavior (Neutral).
// All functions here must be called from the main thread only (SKSE tasks).
namespace Zone
{
	enum class Verdict
	{
		Neutral,
		Forbid,
		Force
	};

	struct Result
	{
		Verdict     verdict{ Verdict::Neutral };
		bool        interior{ false };
		float       contentScore{ 0.0f };  // "lived-in" score (beds, chairs, owned furniture, friendly NPCs...)
		int         lights{ 0 };           // placed lights in the cell
		float       ambient{ -1.0f };      // ambient brightness 0-255 (interiors), -1 if unknown
		std::string reason;                // WHY this verdict (which rule matched)
		std::string detail;                // raw numbers behind the decision
	};

	[[nodiscard]] const char* ToString(Verdict a_v);

	// a_fallbackLoc is used when the cell has no Location (common for modded interiors).
	[[nodiscard]] Result Evaluate(RE::TESObjectCELL* a_cell, RE::BGSLocation* a_fallbackLoc);

	// Drop every cache (load game, new game, settings changed).
	void Invalidate();
}
