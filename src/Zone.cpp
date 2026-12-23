#include "Zone.h"

#include "Settings.h"

namespace Zone
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		using Each = RE::BSContainer::ForEachResult;

		// ---------------------------------------------------------------------
		// "Lived-in" content score weights. These are starting values; tune after testing.
		// The score only looks at the CELL'S CONTENT (furniture, ownership, friendly NPCs).
		// Lights and ambient are handled separately, and names/types come first.
		// ---------------------------------------------------------------------
		constexpr float W_BED = 2.5f, CAP_BED = 6.0f;
		constexpr float W_SEAT = 0.5f, CAP_SEAT = 3.0f;
		constexpr float W_CRAFT = 1.0f, CAP_CRAFT = 3.0f;
		constexpr float W_OWNED = 0.25f, CAP_OWNED = 4.0f;
		constexpr float W_WINDOW = 0.5f, CAP_WINDOW = 3.0f;
		constexpr float W_SETTLE_PATH = 0.05f, CAP_SETTLE_PATH = 3.0f;
		constexpr float W_CELL_OWNER = 2.5f;                      // the cell itself has an owner (XOWN)
		constexpr float W_PUBLIC_AREA = 1.5f;                     // "Public Area" cell flag
		constexpr float W_FRIENDLY = 0.75f, CAP_FRIENDLY = 3.0f;  // non-hostile, non-follower NPCs
		constexpr int   MIN_MODEL_REFS = 20;                      // dungeon-model ratio needs at least this many modelled refs
		constexpr auto  POP_TTL = std::chrono::seconds(15);       // re-scan NPC population this often
		constexpr auto  EXT_TTL = std::chrono::seconds(60);       // re-count exterior lights this often
		constexpr RE::FormID CURRENT_FOLLOWER_FACTION = 0x0005C84E;  // Skyrim.esm

		// ---------------------------------------------------------------------
		// Text helpers
		// ---------------------------------------------------------------------
		std::string Lower(std::string s)
		{
			std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}

		// Lower-case alphanumeric words: "Bilegulch Long-House (Orc)" -> bilegulch, long, house, orc
		std::vector<std::string> Tokenize(std::string_view a_text)
		{
			std::vector<std::string> out;
			std::string              cur;
			for (unsigned char c : a_text) {
				if (std::isalnum(c)) {
					cur.push_back(static_cast<char>(std::tolower(c)));
				} else if (!cur.empty()) {
					out.push_back(std::move(cur));
					cur.clear();
				}
			}
			if (!cur.empty()) out.push_back(std::move(cur));
			return out;
		}

		// A word matches if it equals the pattern, is its plural, or is a compound word ending in it
		// ("Longhouse", "Guardhouse"). Compounds only count for patterns of 5+ letters, so that short
		// patterns like "mine", "hive" or "inn" do not fire on "Determine", "Archive" or "Hidden".
		bool TokenMatches(const std::string& a_token, const std::string& a_pattern)
		{
			if (a_token == a_pattern || a_token == a_pattern + "s" || a_token == a_pattern + "es") {
				return true;
			}
			return a_pattern.size() >= 5 && a_token.size() > a_pattern.size() && a_token.ends_with(a_pattern);
		}

		// Returns the matching word from a_words, or "" if none matches.
		std::string FindWordHit(std::string_view a_text, const std::vector<std::string>& a_words)
		{
			if (a_text.empty()) return {};
			const auto toks = Tokenize(a_text);
			if (toks.empty()) return {};

			for (const auto& w : a_words) {
				const auto wt = Tokenize(w);
				if (wt.empty()) continue;
				if (wt.size() == 1) {
					for (const auto& t : toks) {
						if (TokenMatches(t, wt[0])) return w;
					}
				} else if (toks.size() >= wt.size()) {  // multi-word phrase: consecutive exact words
					for (std::size_t i = 0; i + wt.size() <= toks.size(); ++i) {
						bool ok = true;
						for (std::size_t j = 0; j < wt.size(); ++j) {
							if (toks[i + j] != wt[j]) { ok = false; break; }
						}
						if (ok) return w;
					}
				}
			}
			return {};
		}

		// Location "types" are keywords such as LocTypeInn. We match substrings of their editor IDs
		// (case-insensitive), so no exact keyword list is needed and modded types are caught too.
		std::string FindTypeHit(RE::BGSLocation* a_loc, const std::vector<std::string>& a_words)
		{
			std::string hit;
			if (!a_loc) return hit;
			a_loc->ForEachKeyword([&](RE::BGSKeyword* a_kw) {
				if (!a_kw) return Each::kContinue;
				const char* id = a_kw->GetFormEditorID();
				if (!id || !*id) return Each::kContinue;
				const auto lid = Lower(id);
				for (const auto& w : a_words) {
					const auto lw = Lower(w);
					if (!lw.empty() && lid.find(lw) != std::string::npos) {
						hit = id;
						return Each::kStop;
					}
				}
				return Each::kContinue;
			});
			return hit;
		}

		// ---------------------------------------------------------------------
		// A single rule outcome: a verdict plus the human-readable reason behind it
		// ---------------------------------------------------------------------
		struct Hit
		{
			Verdict     v{ Verdict::Neutral };
			std::string why;
		};

		// Settlement words are checked first: restrictions win over dungeon words.
		Hit NameHit(std::string_view a_text, const char* a_label)
		{
			const auto& cfg = Settings::Get();
			if (const auto w = FindWordHit(a_text, cfg.settlementNameWords); !w.empty()) {
				return { Verdict::Forbid, std::format("{} '{}' contains dwelling word '{}'", a_label, a_text, w) };
			}
			if (const auto w = FindWordHit(a_text, cfg.dungeonNameWords); !w.empty()) {
				return { Verdict::Force, std::format("{} '{}' contains dungeon word '{}'", a_label, a_text, w) };
			}
			return {};
		}

		Hit TypeHit(RE::BGSLocation* a_loc, const char* a_label)
		{
			const auto& cfg = Settings::Get();
			if (!a_loc) return {};
			const auto strong = FindTypeHit(a_loc, cfg.settlementTypeWords);
			const auto soft = FindTypeHit(a_loc, cfg.softSettlementTypeWords);
			const auto dung = FindTypeHit(a_loc, cfg.dungeonTypeWords);

			if (!strong.empty()) return { Verdict::Forbid, std::format("{} {}", a_label, strong) };
			if (!dung.empty() && soft.empty()) return { Verdict::Force, std::format("{} {}", a_label, dung) };
			if (!soft.empty() && dung.empty()) return { Verdict::Forbid, std::format("{} {}", a_label, soft) };
			return {};  // nothing recognizable, or a settlement/dungeon conflict: let the other rules decide
		}

		Hit ParentHit(RE::BGSLocation* a_loc)
		{
			int depth = 0;
			for (auto* p = a_loc ? a_loc->parentLoc : nullptr; p && depth < 4; p = p->parentLoc, ++depth) {
				const char* n = p->GetName() ? p->GetName() : "";
				if (auto h = NameHit(n, "parent location name"); h.v != Verdict::Neutral) return h;
				if (auto h = TypeHit(p, "parent location type"); h.v != Verdict::Neutral) return h;
			}
			return {};
		}

		// ---------------------------------------------------------------------
		// Per-base-object traits (cached so path strings are not re-evaluated)
		// ---------------------------------------------------------------------
		struct Traits
		{
			bool light{ false };  // LIGH placed in the world (not a carryable item)
			bool lightModel{ false };
			bool hasModel{ false };
			bool bed{ false };
			bool seat{ false };
			bool craft{ false };
			bool window{ false };
			bool dungeonPath{ false };
			bool settlePath{ false };
			bool ownable{ false };  // furniture/container: relevant for ownership counting
		};
		std::unordered_map<RE::FormID, Traits> g_traits;

		std::string NormPath(const char* a_path)
		{
			std::string s = a_path ? a_path : "";
			for (auto& c : s) {
				c = (c == '/') ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			}
			return s;
		}

		bool ContainsAny(const std::string& a_s, std::initializer_list<std::string_view> a_needles)
		{
			for (auto n : a_needles) {
				if (a_s.find(n) != std::string::npos) return true;
			}
			return false;
		}

		bool StartsWithAny(const std::string& a_s, const std::vector<std::string>& a_prefixes)
		{
			for (const auto& p : a_prefixes) {
				std::string lp = NormPath(p.c_str());
				if (!lp.empty() && a_s.rfind(lp, 0) == 0) return true;
			}
			return false;
		}

		const Traits& GetTraits(RE::TESBoundObject* a_base)
		{
			const auto id = a_base->GetFormID();
			if (const auto it = g_traits.find(id); it != g_traits.end()) {
				return it->second;
			}

			const auto& cfg = Settings::Get();
			Traits      t{};

			if (a_base->Is(RE::FormType::Light)) {
				const auto* l = a_base->As<RE::TESObjectLIGH>();
				t.light = l && !l->CanBeCarried();
			}

			std::string path;
			if (auto* model = skyrim_cast<RE::TESModel*>(a_base)) {
				path = NormPath(model->GetModel());
				t.hasModel = !path.empty();
				t.lightModel = ContainsAny(path, { "candle", "torch", "lantern", "sconce", "chandelier", "brazier", "lamp", "campfire", "hearth", "fireplace", "firepit" });
				t.window = ContainsAny(path, { "window", "shutter" });
				t.dungeonPath = StartsWithAny(path, cfg.dungeonModelPrefixes);
				t.settlePath = StartsWithAny(path, cfg.settlementModelPrefixes);
			}

			if (a_base->Is(RE::FormType::Furniture)) {
				t.ownable = true;
				if (const auto* f = a_base->As<RE::TESFurniture>()) {
					const bool bedroll = path.find("bedroll") != std::string::npos;
					if (f->furnFlags.any(RE::TESFurniture::ActiveMarker::kCanSleep)) {
						t.bed = !bedroll;  // bedrolls (camps) do not count as a dwelling
					} else if (f->furnFlags.any(RE::TESFurniture::ActiveMarker::kCanSit)) {
						t.seat = true;
					}
					if (f->workBenchData.benchType.get() != RE::TESFurniture::WorkBenchData::BenchType::kNone) {
						t.craft = true;
					}
				}
			} else if (a_base->Is(RE::FormType::Container)) {
				t.ownable = true;
			}

			return g_traits.emplace(id, t).first->second;
		}

		// ---------------------------------------------------------------------
		// Time of day. Uses the ACTIVE climate, so extra worldspaces with their
		// own climate behave correctly.
		// ---------------------------------------------------------------------
		bool IsNight()
		{
			static bool logged = false;
			const auto& cfg = Settings::Get();
			const auto* sky = RE::Sky::GetSingleton();
			if (!sky) {
				return false;
			}

			float sunriseBegin = 5.0f, sunriseEnd = 6.0f, sunsetBegin = 19.0f, sunsetEnd = 20.0f;
			if (const auto* climate = sky->currentClimate) {
				// The climate stores times in 10-minute units.
				sunriseBegin = climate->timing.sunrise.begin / 6.0f;
				sunriseEnd = climate->timing.sunrise.end / 6.0f;
				sunsetBegin = climate->timing.sunset.begin / 6.0f;
				sunsetEnd = climate->timing.sunset.end / 6.0f;
			}

			const float nightStart = (sunsetBegin + sunsetEnd) * 0.5f + cfg.duskShiftHours;
			const float nightEnd = (sunriseBegin + sunriseEnd) * 0.5f + cfg.dawnShiftHours;
			if (!logged && cfg.debugLog) {
				logged = true;
				logger::debug("Climate: sunrise {:.2f}-{:.2f}, sunset {:.2f}-{:.2f} => night {:.2f} to {:.2f}", sunriseBegin, sunriseEnd, sunsetBegin, sunsetEnd, nightStart, nightEnd);
			}

			const float hour = sky->currentGameHour;
			return hour >= nightStart || hour < nightEnd;
		}

		// ---------------------------------------------------------------------
		// Per-cell cache
		// ---------------------------------------------------------------------
		struct Entry
		{
			bool        interior{ false };
			bool        skyLit{ false };
			bool        noSkyWorld{ false };
			bool        overridden{ false };
			Verdict     overrideVerdict{ Verdict::Neutral };
			std::string overrideWhy;

			// Name/type rules (computed once per cell)
			Hit cellName, locName, locType, parent;

			// Structure (scanned once)
			float sStruct{ 0.0f };
			float modelRatio{ 0.0f };
			int   lights{ 0 };
			float ambient{ -1.0f };

			// NPC population (re-scanned periodically)
			float sPop{ 0.0f };
			int   hostiles{ 0 };
			int   friendlies{ 0 };

			bool              hasLast{ false };
			Verdict           last{ Verdict::Neutral };
			std::string       detail;
			Clock::time_point popStamp{};
			Clock::time_point extStamp{};
		};
		std::unordered_map<RE::FormID, Entry> g_cache;

		float AmbientLuminance(RE::TESObjectCELL* a_cell)
		{
			const auto* d = a_cell->GetLighting();
			if (!d) {
				return -1.0f;
			}
			auto lum = [](const RE::Color& c) { return 0.2126f * c.red + 0.7152f * c.green + 0.0722f * c.blue; };
			return std::max(lum(d->ambient), lum(d->directional) * 0.6f);
		}

		bool CheckOverrides(RE::TESObjectCELL* a_cell, RE::BGSLocation* a_loc, Entry& a_e)
		{
			const auto& cfg = Settings::Get();
			auto        set = [&](Verdict v, const char* why) {
                a_e.overridden = true;
                a_e.overrideVerdict = v;
                a_e.overrideWhy = std::string("override (") + why + ")";
                return true;
			};

			if (cfg.forbidCellIDs.contains(a_cell->GetFormID())) return set(Verdict::Forbid, "cell");
			if (cfg.forceCellIDs.contains(a_cell->GetFormID())) return set(Verdict::Force, "cell");

			int depth = 0;
			for (auto* l = a_loc; l && depth < 5; l = l->parentLoc, ++depth) {
				if (cfg.forbidLocIDs.contains(l->GetFormID())) return set(Verdict::Forbid, "location");
				if (cfg.forceLocIDs.contains(l->GetFormID())) return set(Verdict::Force, "location");
			}
			if (a_loc) {
				for (const auto& kw : cfg.forbidKeywords) {
					if (a_loc->HasKeywordByEditorID(kw)) return set(Verdict::Forbid, "keyword");
				}
				for (const auto& kw : cfg.forceKeywords) {
					if (a_loc->HasKeywordByEditorID(kw)) return set(Verdict::Force, "keyword");
				}
			}
			return false;
		}

		void ScanStructure(RE::TESObjectCELL* a_cell, Entry& a_e)
		{
			float lights = 0, beds = 0, seats = 0, craft = 0, owned = 0, windows = 0, settlePath = 0;
			int   modelRefs = 0, dungeonRefs = 0;
			int   budget = 40000;  // hard cap on references scanned per cell

			a_cell->ForEachReference([&](RE::TESObjectREFR* ref) {
				if (!ref) return Each::kContinue;
				if (--budget < 0) return Each::kStop;
				if (ref->IsDisabled() || ref->IsDeleted()) return Each::kContinue;
				auto* base = ref->GetBaseObject();
				if (!base) return Each::kContinue;

				const auto& t = GetTraits(base);
				if (t.light) lights += 1.0f;
				if (t.lightModel) lights += 0.5f;
				if (t.bed) beds += 1.0f;
				if (t.seat) seats += 1.0f;
				if (t.craft) craft += 1.0f;
				if (t.window) windows += 1.0f;
				if (t.settlePath) settlePath += 1.0f;
				if (t.hasModel) ++modelRefs;
				if (t.dungeonPath) ++dungeonRefs;
				if (t.ownable && ref->GetOwner()) owned += 1.0f;
				return Each::kContinue;
			});

			a_e.lights = static_cast<int>(lights);
			a_e.ambient = AmbientLuminance(a_cell);
			a_e.modelRatio = modelRefs >= MIN_MODEL_REFS ? static_cast<float>(dungeonRefs) / static_cast<float>(modelRefs) : 0.0f;

			float s = 0.0f;
			s += std::min(beds * W_BED, CAP_BED);
			s += std::min(seats * W_SEAT, CAP_SEAT);
			s += std::min(craft * W_CRAFT, CAP_CRAFT);
			s += std::min(owned * W_OWNED, CAP_OWNED);
			s += std::min(windows * W_WINDOW, CAP_WINDOW);
			s += std::min(settlePath * W_SETTLE_PATH, CAP_SETTLE_PATH);
			if (a_cell->cellFlags.any(RE::TESObjectCELL::Flag::kPublicArea)) s += W_PUBLIC_AREA;
			if (a_cell->GetActorOwner() || a_cell->GetFactionOwner()) s += W_CELL_OWNER;
			a_e.sStruct = s;

			a_e.detail += std::format("lights={} ambient={:.0f} beds={} seats={} craft={} owned={} windows={} dungeonModels={:.0f}% ", a_e.lights, a_e.ambient, beds, seats, craft, owned, windows, a_e.modelRatio * 100.0f);
		}

		void ScanPopulation(RE::TESObjectCELL* a_cell, Entry& a_e)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			auto* faction = RE::TESForm::LookupByID<RE::TESFaction>(CURRENT_FOLLOWER_FACTION);
			int   hostile = 0, friendly = 0;

			a_cell->ForEachReference([&](RE::TESObjectREFR* ref) {
				auto* actor = ref ? ref->As<RE::Actor>() : nullptr;
				if (!actor || actor == player || actor->IsDead() || actor->IsDisabled()) return Each::kContinue;
				if (actor->IsPlayerTeammate() || (faction && actor->IsInFaction(faction))) return Each::kContinue;
				if (actor->IsHostileToActor(player)) ++hostile;
				else ++friendly;
				return Each::kContinue;
			});

			a_e.hostiles = hostile;
			a_e.friendlies = friendly;
			a_e.sPop = std::min(static_cast<float>(friendly) * W_FRIENDLY, CAP_FRIENDLY);
			a_e.popStamp = Clock::now();
		}

		int CountWorldLights(RE::TESObjectCELL* a_cell)
		{
			int n = 0;
			a_cell->ForEachReference([&](RE::TESObjectREFR* ref) {
				if (ref && !ref->IsDisabled() && !ref->IsDeleted()) {
					if (auto* b = ref->GetBaseObject(); b && GetTraits(b).light) ++n;
				}
				return Each::kContinue;
			});
			return n;
		}

		Entry Build(RE::TESObjectCELL* a_cell, RE::BGSLocation* a_fallbackLoc)
		{
			Entry e;
			e.interior = a_cell->IsInteriorCell();
			auto* loc = a_cell->GetLocation();
			if (!loc) loc = a_fallbackLoc;

			if (CheckOverrides(a_cell, loc, e)) {
				return e;
			}

			if (e.interior) {
				e.skyLit = a_cell->cellFlags.any(RE::TESObjectCELL::Flag::kUseSkyLighting);

				// Rules based on names and types (cheap, computed once).
				const char* cellName = a_cell->GetName();
				e.cellName = NameHit(cellName ? cellName : "", "cell name");
				if (loc) {
					const char* locName = loc->GetName();
					e.locName = NameHit(locName ? locName : "", "location name");
					e.locType = TypeHit(loc, "location type");
					e.parent = ParentHit(loc);
				}

				ScanStructure(a_cell, e);
			} else {
				const auto* ws = a_cell->GetRuntimeData().worldSpace;
				e.noSkyWorld = ws && ws->flags.any(RE::TESWorldSpace::Flag::kNoSky);
				e.lights = CountWorldLights(a_cell);
				e.extStamp = Clock::now();
				e.detail += std::format("worldLights={} noSkyWorld={} ", e.lights, e.noSkyWorld);
			}
			return e;
		}

		Verdict ParseUndecided()
		{
			const auto u = Lower(Settings::Get().undecided);
			if (u == "force") return Verdict::Force;
			if (u == "forbid") return Verdict::Forbid;
			return Verdict::Neutral;
		}
	}

	const char* ToString(Verdict a_v)
	{
		switch (a_v) {
		case Verdict::Forbid: return "FORBID";
		case Verdict::Force: return "FORCE";
		default: return "NEUTRAL";
		}
	}

	void Invalidate()
	{
		g_cache.clear();
		g_traits.clear();
	}

	Result Evaluate(RE::TESObjectCELL* a_cell, RE::BGSLocation* a_fallbackLoc)
	{
		Result r;
		if (!a_cell || !a_cell->IsAttached()) {
			return r;  // cell not ready yet: do not decide anything
		}

		const auto& cfg = Settings::Get();
		const auto  id = a_cell->GetFormID();
		const auto  now = Clock::now();

		auto it = g_cache.find(id);
		if (it == g_cache.end()) {
			it = g_cache.emplace(id, Build(a_cell, a_fallbackLoc)).first;
		}
		auto& e = it->second;

		// Refresh the dynamic parts.
		if (!e.overridden) {
			if (e.interior && now - e.popStamp > POP_TTL) {
				ScanPopulation(a_cell, e);
			} else if (!e.interior && now - e.extStamp > EXT_TTL) {
				e.lights = CountWorldLights(a_cell);
				e.extStamp = now;
			}
		}

		Verdict     v = Verdict::Neutral;
		std::string why;
		auto        set = [&](Verdict a_v, std::string a_why) {
            v = a_v;
            why = std::move(a_why);
		};

		const float S = e.sStruct + e.sPop;
		const float T = cfg.dwellingContentThreshold;
		const bool  night = IsNight();

		if (e.overridden) {
			set(e.overrideVerdict, e.overrideWhy);
		} else if (!e.interior) {
			const bool dark = night || (e.noSkyWorld && cfg.noSkyWorldIsDark);
			if (!dark) {
				if (cfg.forbidInDaylight) set(Verdict::Forbid, "exterior, daytime");
				else set(Verdict::Neutral, "exterior, daytime (vanilla behavior)");
			} else if (cfg.litAreaSuppress && e.lights >= cfg.litAreaThreshold) {
				set(Verdict::Forbid, std::format("exterior, night, but brightly lit ({} lights)", e.lights));
			} else {
				set(Verdict::Force, e.noSkyWorld ? "exterior without sky" : "exterior, night");
			}
		} else {
			// Is the room bright right now? Used to distrust location-level "dungeon" hints.
			const bool litNow = e.lights >= cfg.litLightCount || (e.ambient >= 0.0f && e.ambient >= cfg.litAmbient);
			// A location says "dungeon", but THIS cell is bright and partly lived-in
			// (e.g. a longhouse that belongs to a mine location): do not trust the location.
			auto distrust = [&](const Hit& h) { return h.v == Verdict::Force && litNow && S >= T * 0.5f; };

			if (e.cellName.v != Verdict::Neutral) {  // 1. the cell's own name
				set(e.cellName.v, e.cellName.why);
			} else if (S >= T) {  // 2. the content proves it is lived in
				set(Verdict::Forbid, std::format("lived-in: content score {:.1f} >= {:.1f}", S, T));
			} else if (e.locName.v != Verdict::Neutral && !distrust(e.locName)) {  // 3. the location's name
				set(e.locName.v, e.locName.why);
			} else if (e.locType.v != Verdict::Neutral && !distrust(e.locType)) {  // 4. the location's types
				set(e.locType.v, e.locType.why);
			} else if (e.modelRatio >= cfg.dungeonModelRatio && e.modelRatio > 0.0f) {  // 5. built from dungeon models
				set(Verdict::Force, std::format("built from dungeon models ({:.0f}%)", e.modelRatio * 100.0f));
			} else if (e.parent.v != Verdict::Neutral && !distrust(e.parent)) {  // 6. parent locations
				set(e.parent.v, e.parent.why);
			} else if (e.skyLit) {  // 7. interior lit by the sky: follow the clock
				set(night ? Verdict::Force : Verdict::Forbid, night ? "sky-lit interior, night" : "sky-lit interior, daytime");
			} else {  // 8. lights and ambient
				const bool wasForbid = e.hasLast && e.last == Verdict::Forbid;
				const bool wasForce = e.hasLast && e.last == Verdict::Force;
				const float litLights = static_cast<float>(cfg.litLightCount) * (wasForbid ? 0.8f : 1.0f);
				const float litAmb = cfg.litAmbient * (wasForbid ? 0.85f : 1.0f);
				const float darkLights = static_cast<float>(cfg.darkLightCount) * (wasForce ? 1.25f : 1.0f);
				const float darkAmb = cfg.darkAmbient * (wasForce ? 1.15f : 1.0f);
				const bool  lit = static_cast<float>(e.lights) >= litLights || (e.ambient >= 0.0f && e.ambient >= litAmb);
				const bool  dark = static_cast<float>(e.lights) <= darkLights && (e.ambient < 0.0f || e.ambient <= darkAmb);

				if (lit) set(Verdict::Forbid, std::format("well lit (lights={}, ambient={:.0f})", e.lights, e.ambient));
				else if (dark) set(Verdict::Force, std::format("dark (lights={}, ambient={:.0f})", e.lights, e.ambient));
				else if (e.hostiles > 0) set(Verdict::Force, std::format("dim room with {} hostile(s)", e.hostiles));
				else set(ParseUndecided(), std::format("undecided (lights={}, ambient={:.0f})", e.lights, e.ambient));
			}
		}

		const auto fullDetail = std::format("{}friendly={} hostile={} content={:.1f}", e.detail, e.friendlies, e.hostiles, S);
		if (!e.hasLast || e.last != v) {
			logger::info("Cell {:08X} '{}' ({}) => {} | {} | {}", id, a_cell->GetName() ? a_cell->GetName() : "?",
				e.interior ? "interior" : "exterior", ToString(v), why, fullDetail);
		}
		e.last = v;
		e.hasLast = true;

		r.verdict = v;
		r.interior = e.interior;
		r.contentScore = S;
		r.lights = e.lights;
		r.ambient = e.ambient;
		r.reason = std::move(why);
		r.detail = fullDetail;
		return r;
	}
}
