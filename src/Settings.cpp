#include "Settings.h"

namespace
{
	const std::filesystem::path kIniPath{ "Data/SKSE/Plugins/AdaptiveFollowerTorch.ini" };

	std::mutex g_copyLock;  // guards Copy() against Replace()

	std::string Trim(std::string s)
	{
		auto notSpace = [](unsigned char c) { return !std::isspace(c); };
		s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
		s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
		return s;
	}

	std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	std::string Join(const std::vector<std::string>& a_list)
	{
		std::string out;
		for (const auto& s : a_list) {
			if (!out.empty()) out += ", ";
			out += s;
		}
		return out;
	}

	// Minimal INI parser: [Section], key = value, comments start with ';' or '#'.
	class Ini
	{
	public:
		bool Load(const std::filesystem::path& a_path)
		{
			std::ifstream in(a_path);
			if (!in.is_open()) {
				return false;
			}
			std::string line, section;
			while (std::getline(in, line)) {
				line = Trim(line);
				if (line.empty() || line[0] == ';' || line[0] == '#') {
					continue;
				}
				if (line.front() == '[' && line.back() == ']') {
					section = Lower(Trim(line.substr(1, line.size() - 2)));
					continue;
				}
				const auto eq = line.find('=');
				if (eq == std::string::npos) {
					continue;
				}
				auto key = Lower(Trim(line.substr(0, eq)));
				auto val = Trim(line.substr(eq + 1));
				// Strip a trailing comment: a ';' at the start of the value or after whitespace.
				for (std::size_t i = 0; i < val.size(); ++i) {
					if (val[i] == ';' && (i == 0 || std::isspace(static_cast<unsigned char>(val[i - 1])))) {
						val = Trim(val.substr(0, i));
						break;
					}
				}
				_map[section + "|" + key] = val;
			}
			return true;
		}

		bool Has(const char* s, const char* k) const { return _map.contains(Lower(s) + "|" + Lower(k)); }

		std::string Str(const char* s, const char* k, std::string d) const
		{
			const auto it = _map.find(Lower(s) + "|" + Lower(k));
			return it != _map.end() ? it->second : d;
		}
		bool Bool(const char* s, const char* k, bool d) const
		{
			if (!Has(s, k)) return d;
			const auto v = Lower(Str(s, k, ""));
			return v == "1" || v == "true" || v == "yes" || v == "on";
		}
		int Int(const char* s, const char* k, int d) const
		{
			if (!Has(s, k)) return d;
			try { return std::stoi(Str(s, k, "")); } catch (...) { return d; }
		}
		float Float(const char* s, const char* k, float d) const
		{
			if (!Has(s, k)) return d;
			try { return std::stof(Str(s, k, "")); } catch (...) { return d; }
		}
		std::vector<std::string> List(const char* s, const char* k, const std::vector<std::string>& d) const
		{
			const auto it = _map.find(Lower(s) + "|" + Lower(k));
			if (it == _map.end()) {
				return d;  // key missing: keep the default
			}
			std::vector<std::string> out;
			std::string              cur;
			for (char c : it->second + ",") {
				if (c == ',') {
					if (auto t = Trim(cur); !t.empty()) {
						out.push_back(t);
					}
					cur.clear();
				} else {
					cur.push_back(c);
				}
			}
			return out;  // key present but empty: the list is intentionally empty
		}

	private:
		std::unordered_map<std::string, std::string> _map;
	};

	// "Plugin.esp|0x00ABCDEF" -> FormID (load-order aware)
	RE::FormID ParseForm(const std::string& a_spec)
	{
		const auto bar = a_spec.find('|');
		if (bar == std::string::npos) {
			return 0;
		}
		const auto plugin = Trim(a_spec.substr(0, bar));
		const auto idText = Trim(a_spec.substr(bar + 1));
		try {
			const auto local = static_cast<RE::FormID>(std::stoul(idText, nullptr, 16));
			if (auto* dh = RE::TESDataHandler::GetSingleton()) {
				return dh->LookupFormID(local, plugin);
			}
		} catch (...) {}
		return 0;
	}

	void ResolveList(const std::vector<std::string>& a_in, std::unordered_set<RE::FormID>& a_out)
	{
		a_out.clear();
		for (const auto& spec : a_in) {
			if (const auto id = ParseForm(spec); id != 0) {
				a_out.insert(id);
			} else {
				logger::warn("INI: could not resolve '{}' (plugin not loaded, or wrong format?)", spec);
			}
		}
	}

	// Small helpers for writing the INI.
	const char* B(bool v) { return v ? "true" : "false"; }

	void Line(std::string& out, std::string_view key, const std::string& value, std::string_view comment = {})
	{
		out += std::format("{} = {}", key, value);
		if (!comment.empty()) {
			out += std::format("   ; {}", comment);
		}
		out += '\n';
	}
}

Settings& Settings::Get()
{
	static Settings s;
	return s;
}

Settings Settings::Copy()
{
	std::scoped_lock l{ g_copyLock };
	return Get();
}

Settings Settings::Defaults()
{
	return Settings{};
}

void Settings::Replace(Settings a_new)
{
	std::scoped_lock l{ g_copyLock };
	Get() = std::move(a_new);
}

bool Settings::LoadFromIni()
{
	Settings s;  // starts from factory defaults
	Ini      ini;
	const bool existed = ini.Load(kIniPath);
	if (!existed) {
		logger::warn("INI not found ({}); using defaults and creating it.", kIniPath.string());
	}

	s.enabled = ini.Bool("General", "bEnabled", s.enabled);
	s.pollMs = std::clamp(ini.Int("General", "iPollMs", s.pollMs), 250, 10000);
	s.followerRadius = ini.Float("General", "fFollowerRadius", s.followerRadius);
	s.debugLog = ini.Bool("General", "bDebugLog", s.debugLog);
	s.debugNotify = ini.Bool("General", "bDebugNotify", s.debugNotify);

	s.maxTorchFollowers = std::clamp(ini.Int("Torches", "iMaxTorchFollowers", s.maxTorchFollowers), 0, 20);
	s.allowTorchInCombat = ini.Bool("Torches", "bAllowTorchInCombat", s.allowTorchInCombat);
	s.forceOverOffhand = ini.Bool("Torches", "bForceOverOffhand", s.forceOverOffhand);
	s.giveTorchIfMissing = ini.Bool("Torches", "bGiveTorchIfMissing", s.giveTorchIfMissing);
	s.skipSneaking = ini.Bool("Torches", "bSkipSneaking", s.skipSneaking);
	s.holdEngineEvaluation = ini.Bool("Torches", "bHoldEngineEvaluation", s.holdEngineEvaluation);
	s.settleSeconds = std::clamp(ini.Float("Torches", "fSettleSeconds", s.settleSeconds), 1.0f, 20.0f);

	s.includeTeammates = ini.Bool("Followers", "bIncludeTeammates", s.includeTeammates);
	s.includeFollowerFaction = ini.Bool("Followers", "bIncludeFollowerFaction", s.includeFollowerFaction);
	s.includeFollowPackage = ini.Bool("Followers", "bIncludeFollowPackage", s.includeFollowPackage);
	s.extraFactions = ini.List("Followers", "sExtraFactions", s.extraFactions);
	s.excludeKeywords = ini.List("Followers", "sExcludeKeywords", s.excludeKeywords);
	s.neverTorchActors = ini.List("Followers", "sNeverTorchActors", s.neverTorchActors);
	s.ignoredActors = ini.List("Followers", "sIgnoredActors", s.ignoredActors);

	s.hotkeyEnabled = ini.Bool("Hotkey", "bEnabled", s.hotkeyEnabled);
	s.hotkeyKey = std::clamp(ini.Int("Hotkey", "iToggleOffKey", s.hotkeyKey), 0, 255);
	s.hotkeyModifier = std::clamp(ini.Int("Hotkey", "iToggleOffModifier", s.hotkeyModifier), 0, 255);

	s.duskShiftHours = ini.Float("Exterior", "fDuskShiftHours", s.duskShiftHours);
	s.dawnShiftHours = ini.Float("Exterior", "fDawnShiftHours", s.dawnShiftHours);
	s.forbidInDaylight = ini.Bool("Exterior", "bForbidInDaylight", s.forbidInDaylight);
	s.litAreaSuppress = ini.Bool("Exterior", "bLitAreaSuppress", s.litAreaSuppress);
	s.litAreaThreshold = ini.Int("Exterior", "iLitAreaThreshold", s.litAreaThreshold);
	s.noSkyWorldIsDark = ini.Bool("Exterior", "bNoSkyWorldIsDark", s.noSkyWorldIsDark);

	s.settlementNameWords = ini.List("Interior", "sSettlementNameWords", s.settlementNameWords);
	s.dungeonNameWords = ini.List("Interior", "sDungeonNameWords", s.dungeonNameWords);
	s.settlementTypeWords = ini.List("Interior", "sSettlementTypeWords", s.settlementTypeWords);
	s.softSettlementTypeWords = ini.List("Interior", "sSoftSettlementTypeWords", s.softSettlementTypeWords);
	s.dungeonTypeWords = ini.List("Interior", "sDungeonTypeWords", s.dungeonTypeWords);
	s.dwellingContentThreshold = ini.Float("Interior", "fDwellingContentThreshold", s.dwellingContentThreshold);
	s.dungeonModelRatio = ini.Float("Interior", "fDungeonModelRatio", s.dungeonModelRatio);
	s.litLightCount = ini.Int("Interior", "iLitLightCount", s.litLightCount);
	s.darkLightCount = ini.Int("Interior", "iDarkLightCount", s.darkLightCount);
	s.litAmbient = ini.Float("Interior", "fLitAmbient", s.litAmbient);
	s.darkAmbient = ini.Float("Interior", "fDarkAmbient", s.darkAmbient);
	s.undecided = ini.Str("Interior", "sUndecided", s.undecided);
	s.dungeonModelPrefixes = ini.List("Interior", "sDungeonModelPrefixes", s.dungeonModelPrefixes);
	s.settlementModelPrefixes = ini.List("Interior", "sSettlementModelPrefixes", s.settlementModelPrefixes);

	s.forbidCells = ini.List("Overrides", "sForbidCells", s.forbidCells);
	s.forceCells = ini.List("Overrides", "sForceCells", s.forceCells);
	s.forbidLocations = ini.List("Overrides", "sForbidLocations", s.forbidLocations);
	s.forceLocations = ini.List("Overrides", "sForceLocations", s.forceLocations);
	s.forbidKeywords = ini.List("Overrides", "sForbidKeywords", s.forbidKeywords);
	s.forceKeywords = ini.List("Overrides", "sForceKeywords", s.forceKeywords);

	Replace(std::move(s));
	return existed;
}

void Settings::Resolve()
{
	auto& s = Get();
	ResolveList(s.forbidCells, s.forbidCellIDs);
	ResolveList(s.forceCells, s.forceCellIDs);
	ResolveList(s.forbidLocations, s.forbidLocIDs);
	ResolveList(s.forceLocations, s.forceLocIDs);
	ResolveList(s.extraFactions, s.extraFactionIDs);
	ResolveList(s.neverTorchActors, s.neverTorchActorIDs);
	ResolveList(s.ignoredActors, s.ignoredActorIDs);
}

RE::FormID Settings::ResolveSpec(const std::string& a_spec)
{
	return ParseForm(a_spec);
}

void Settings::ApplyLogLevel()
{
	const auto level = Get().debugLog ? spdlog::level::debug : spdlog::level::info;
	spdlog::default_logger()->set_level(level);
	spdlog::default_logger()->flush_on(level);
}

void Settings::Save() const
{
	std::string o;
	o += "; =====================================================================\n";
	o += ";  AdaptiveFollowerTorch.ini  ->  Data/SKSE/Plugins/AdaptiveFollowerTorch.ini\n";
	o += ";  You can edit this file by hand, or in-game through SKSE Menu Framework\n";
	o += ";  (Mod Control Panel -> Adaptive Follower Torch). Menu changes are written here.\n";
	o += "; =====================================================================\n\n";

	o += "[General]\n";
	Line(o, "bEnabled", B(enabled), "master switch");
	Line(o, "iPollMs", std::to_string(pollMs), "evaluation interval, 250-10000 ms");
	Line(o, "fFollowerRadius", std::format("{}", followerRadius), "radius around the player (game units, ~70 units = 1 meter)");
	Line(o, "bDebugLog", B(debugLog), "verbose decisions in SKSE/AdaptiveFollowerTorch.log");
	Line(o, "bDebugNotify", B(debugNotify), "on-screen message when the player's cell verdict changes (for tuning)");

	o += "\n[Torches]\n";
	Line(o, "iMaxTorchFollowers", std::to_string(maxTorchFollowers), "max followers holding a torch at once (0 = unlimited); the closest ones to the player win");
	Line(o, "bAllowTorchInCombat", B(allowTorchInCombat), "in combat: one-handed weapon / magic may hold a torch, two-handed weapon / bow never");
	Line(o, "bForceOverOffhand", B(forceOverOffhand), "out of combat: may replace a shield/spell in the left hand with a torch");
	Line(o, "bGiveTorchIfMissing", B(giveTorchIfMissing), "add one torch if the follower has none (off = never touches inventories)");
	Line(o, "bSkipSneaking", B(skipSneaking), "do not force a torch while the follower is sneaking");
	Line(o, "bHoldEngineEvaluation", B(holdEngineEvaluation), "only for followers the engine keeps re-equipping a torch on: pause its torch logic (stops flicker); auto-disables itself if it does not work");
	Line(o, "fSettleSeconds", std::format("{}", settleSeconds), "after loading, a cell change or a teleport, leave a follower's equipment alone this many seconds (1-20)");

	o += "\n[Followers]\n";
	Line(o, "bIncludeTeammates", B(includeTeammates), "everyone flagged as a player teammate (almost every follower framework does this)");
	Line(o, "bIncludeFollowerFaction", B(includeFollowerFaction), "members of CurrentFollowerFaction");
	Line(o, "bIncludeFollowPackage", B(includeFollowPackage), "NPCs currently running a Follow package");
	Line(o, "sExtraFactions", Join(extraFactions), "extra factions, comma separated: Plugin.esp|0xFormID");
	Line(o, "sExcludeKeywords", Join(excludeKeywords), "NPC/race keyword editor IDs that are never touched");
	Line(o, "sNeverTorchActors", Join(neverTorchActors), "followers that NEVER hold a torch (set from the Status page of the menu): Plugin.esp|0xFormID of the base NPC");
	Line(o, "sIgnoredActors", Join(ignoredActors), "followers whose equipment is NEVER touched at all (hands off), same format");

	o += "\n[Hotkey]\n";
	Line(o, "bEnabled", B(hotkeyEnabled), "hotkey that toggles 'all follower torches off' <-> automatic");
	Line(o, "iToggleOffKey", std::to_string(hotkeyKey), "DirectInput scan code of the key (0 = not set); easiest to set in the menu");
	Line(o, "iToggleOffModifier", std::to_string(hotkeyModifier), "optional key that must be held together with it (0 = none)");

	o += "\n[Exterior]\n";
	Line(o, "fDuskShiftHours", std::format("{}", duskShiftHours), "shift the start of night (hours); + = later");
	Line(o, "fDawnShiftHours", std::format("{}", dawnShiftHours), "shift the end of night (hours); + = night lasts longer");
	Line(o, "bForbidInDaylight", B(forbidInDaylight), "daytime in exteriors: torches forbidden");
	Line(o, "bLitAreaSuppress", B(litAreaSuppress), "night, but the exterior cell is very bright (towns): forbidden");
	Line(o, "iLitAreaThreshold", std::to_string(litAreaThreshold), "light references per exterior cell that count as 'bright'");
	Line(o, "bNoSkyWorldIsDark", B(noSkyWorldIsDark), "worldspaces without a sky (Blackreach etc.) are always treated as dark");

	o += "\n[Interior]\n";
	o += "; Decision order for an interior cell (first match wins):\n";
	o += ";   1 cell name words, 2 lived-in furniture/ownership, 3 location name words, 4 location type keywords,\n";
	o += ";   5 dungeon models, 6 parent locations, 7 sky-lit interior, 8 lights + ambient.\n";
	o += "; Name words match whole words; plurals and compound words ('Longhouse', 'Guardhouse') count.\n";
	Line(o, "sSettlementNameWords", Join(settlementNameWords), "cell/location names containing these => FORBID (houses, shops, temples, palaces, barracks...)");
	Line(o, "sDungeonNameWords", Join(dungeonNameWords), "cell/location names containing these => FORCE (mines, caves, ruins, crypts...)");
	o += "; Location types: substrings of the location keyword editor IDs (case-insensitive), so 'house' matches LocTypeHouse, LocTypePlayerHouse...\n";
	Line(o, "sSettlementTypeWords", Join(settlementTypeWords), "location types that mean 'definitely a dwelling/shop/temple...' => FORBID");
	Line(o, "sSoftSettlementTypeWords", Join(softSettlementTypeWords), "location types that mean 'inhabited' => FORBID, unless a dungeon type is present too");
	Line(o, "sDungeonTypeWords", Join(dungeonTypeWords), "location types that mean dungeon / mine / ruin / cave / lair => FORCE");
	Line(o, "fDwellingContentThreshold", std::format("{}", dwellingContentThreshold), "beds/chairs/owned furniture/friendly NPCs score that proves 'lived-in' => FORBID");
	Line(o, "fDungeonModelRatio", std::format("{}", dungeonModelRatio), "share of Meshes\\Dungeons models that proves 'dungeon' => FORCE");
	Line(o, "iLitLightCount", std::to_string(litLightCount), "this many placed lights = brightly lit room => FORBID");
	Line(o, "iDarkLightCount", std::to_string(darkLightCount), "at most this many lights (and dark ambient) = dark room => FORCE");
	Line(o, "fLitAmbient", std::format("{}", litAmbient), "ambient brightness 0-255 that counts as bright");
	Line(o, "fDarkAmbient", std::format("{}", darkAmbient), "ambient brightness 0-255 that counts as dark");
	Line(o, "sUndecided", undecided, "nothing conclusive: Neutral | Force | Forbid");
	Line(o, "sDungeonModelPrefixes", Join(dungeonModelPrefixes), "model path prefixes (relative to Meshes) typical of dungeons");
	Line(o, "sSettlementModelPrefixes", Join(settlementModelPrefixes), "weak hint: model path prefixes typical of town buildings");

	o += "\n[Overrides]\n";
	o += "; Overrides ALWAYS win. Format: Plugin.esp|0x00ABCDEF (local FormID without load-order index; get it from xEdit,\n";
	o += "; or use the 'Status' page of the in-game menu which can add the current cell/location for you).\n";
	Line(o, "sForbidCells", Join(forbidCells));
	Line(o, "sForceCells", Join(forceCells));
	Line(o, "sForbidLocations", Join(forbidLocations));
	Line(o, "sForceLocations", Join(forceLocations));
	Line(o, "sForbidKeywords", Join(forbidKeywords), "location keyword editor IDs");
	Line(o, "sForceKeywords", Join(forceKeywords), "location keyword editor IDs");

	try {
		std::ofstream out(kIniPath, std::ios::trunc);
		if (!out.is_open()) {
			logger::error("Could not write {}", kIniPath.string());
			return;
		}
		out << o;
		logger::info("Settings saved to {}", kIniPath.string());
	} catch (const std::exception& e) {
		logger::error("Saving the INI failed: {}", e.what());
	}
}
