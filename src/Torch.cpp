#include "Torch.h"

namespace Torch
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		using Zone::Verdict;
		using namespace std::chrono_literals;

		constexpr RE::FormID CURRENT_FOLLOWER_FACTION = 0x0005C84E;  // Skyrim.esm
		constexpr RE::FormID VANILLA_TORCH = 0x0001D4EC;             // Skyrim.esm "Torch01" (verify in xEdit)
		constexpr float      HOLD_VALUE = 1.0e9f;                    // "do not evaluate torches for a very long time"
		constexpr float      STICKY_DISTANCE = 400.0f;               // the current torch bearer keeps its slot unless someone is this much closer
		constexpr float      TELEPORT_DISTANCE = 1500.0f;            // moved further than this between two cycles = teleported
		constexpr auto       ARMED_EQUIP_COOLDOWN = 4s;              // min. time between our equip actions while armed
		constexpr auto       EQUIP_COOLDOWN = 1500ms;                // min. time between our equip actions otherwise
		constexpr auto       UNEQUIP_COOLDOWN = 1500ms;              // min. time between our unequip attempts

		// State shared with the equip-event thread (guarded by g_lock).
		struct Shared
		{
			Verdict           verdict{ Verdict::Neutral };  // effective verdict of the last cycle (Neutral while settling)
			int               reverts{ 0 };                 // engine/others equipped a torch although it is forbidden
			Clock::time_point windowStart{};
			Clock::time_point forbidBackoffUntil{};         // stops the immediate "take it away again" reaction
			Clock::time_point forceBackoffUntil{};          // stops OUR equipping (never stops us from taking a torch away)
			Clock::time_point ignoreEquipUntil{};           // our own repair re-equip: do not react to it
			bool              holdActive{ false };          // engine torch evaluation is currently held for this actor
			Clock::time_point holdSince{};
		};

		// State used on the main thread only (no lock needed).
		struct Local
		{
			bool              selected{ false };  // currently one of the allowed torch bearers
			bool              holding{ false };   // we currently hold the engine's torch evaluation
			Clock::time_point holdStamp{};
			Clock::time_point lastEquipChange{};
			Clock::time_point lastUnequip{};
			Clock::time_point suppressLockUntil{};
			Clock::time_point stubbornUntil{};  // something keeps putting the torch back: stop trying for a while
			Clock::time_point unequipWindow{};
			Clock::time_point forceWindow{};
			Clock::time_point settleUntil{};    // do not touch equipment before this moment
			bool              combatLocked{ false };  // the combat AI took the left hand: leave it alone until combat ends
			bool              hadTorch{ false };
			bool              seen{ false };
			RE::FormID        lastCell{ 0 };
			RE::NiPoint3      lastPos{};
			int               forceEquips{ 0 };
			int               unequipFails{ 0 };
			// Repair of a torch that is still VISIBLE although the equipment data says it is gone.
			int               ghostCycles{ 0 };
			int               repairStage{ 0 };  // 0 none, 1 3D refreshed, 2 torch re-equipped, 3 taken off again
			bool              manualFix{ false };
			Clock::time_point nextRepair{};
		};

		std::mutex                             g_lock;
		std::unordered_map<RE::FormID, Shared> g_shared;
		std::unordered_map<RE::FormID, Local>  g_local;  // main thread only
		int                                    g_holdFailures{ 0 };
		Clock::time_point                      g_holdFailWindow{};
		std::atomic_bool                       g_holdDisabled{ false };

		std::atomic_bool         g_manualOff{ false };
		std::atomic_bool         g_fixRequested{ false };  // "Fix stuck torches" button
		std::atomic<Clock::rep>  g_globalSettleUntil{ 0 };

		std::mutex g_snapLock;  // guards g_snapshot
		Snapshot   g_snapshot;

		std::atomic<int> g_pollMs{ 1000 };

		enum class Hand
		{
			Free,       // unarmed, spell, or nothing
			OneHanded,  // one-handed weapon or staff
			TwoHanded   // two-handed weapon, bow, crossbow
		};

		// One follower being evaluated this cycle.
		struct Work
		{
			RE::FormID   id{ 0 };
			RE::Actor*   actor{ nullptr };
			Zone::Result zone;
			float        dist{ 0.0f };
			Verdict      effective{ Verdict::Neutral };
			std::string  note;
			std::string  baseSpec;
			Mode         mode{ Mode::Automatic };
			bool         armed{ false };
			bool         ignored{ false };   // "hands off"
			bool         settling{ false };  // loading / teleport in progress: no equipment calls at all
			bool         eligible{ false };  // a Force candidate that can actually hold a torch right now
			bool         selected{ false };  // chosen as one of the torch bearers
		};

		// ------------------------------------------------------------------
		// Time helpers
		// ------------------------------------------------------------------
		void ExtendGlobalSettle(float a_seconds)
		{
			const auto until = (Clock::now() + std::chrono::milliseconds(static_cast<int>(a_seconds * 1000.0f))).time_since_epoch().count();
			auto       cur = g_globalSettleUntil.load();
			while (until > cur && !g_globalSettleUntil.compare_exchange_weak(cur, until)) {}
		}

		bool GlobalSettling()
		{
			return Clock::now().time_since_epoch().count() < g_globalSettleUntil.load();
		}

		// ------------------------------------------------------------------
		// Helpers
		// ------------------------------------------------------------------
		// Identifies the "area" a reference is in: the interior cell, or the whole exterior worldspace.
		RE::FormID AreaKey(RE::TESObjectREFR* a_ref)
		{
			auto* cell = a_ref->GetParentCell();
			if (cell && cell->IsInteriorCell()) return cell->GetFormID();
			const auto* world = a_ref->GetWorldspace();
			return world ? world->GetFormID() : 0;
		}

		std::string MakeSpec(const RE::TESForm* a_form)
		{
			if (!a_form) return {};
			const auto* file = a_form->GetFile(0);
			if (!file) return {};
			return std::format("{}|0x{:08X}", file->GetFilename(), a_form->GetLocalFormID());
		}

		RE::TESObjectLIGH* HeldTorch(RE::Actor* a_actor)
		{
			auto* left = a_actor->GetEquippedObject(true);
			auto* light = left ? left->As<RE::TESObjectLIGH>() : nullptr;
			return (light && light->CanBeCarried()) ? light : nullptr;
		}

		RE::TESBoundObject* FindTorch(RE::Actor* a_actor)
		{
			auto inv = a_actor->GetInventory([](RE::TESBoundObject& a_obj) {
				auto* l = a_obj.As<RE::TESObjectLIGH>();
				return l && l->CanBeCarried();
			});
			for (auto& [obj, data] : inv) {
				if (obj && data.first > 0) {
					return obj;
				}
			}

			if (Settings::Get().giveTorchIfMissing) {
				if (auto* torch = RE::TESForm::LookupByID<RE::TESObjectLIGH>(VANILLA_TORCH); torch && torch->CanBeCarried()) {
					a_actor->AddObjectToContainer(torch, nullptr, 1, nullptr);
					return torch;
				}
			}
			return nullptr;
		}

		bool IsTwoHandedLike(const RE::TESObjectWEAP* a_weapon)
		{
			return a_weapon->IsTwoHandedSword() || a_weapon->IsTwoHandedAxe() || a_weapon->IsBow() || a_weapon->IsCrossbow();
		}

		// What is in the right hand decides whether the left hand can ever carry a torch.
		Hand RightHand(RE::Actor* a_actor)
		{
			auto* obj = a_actor->GetEquippedObject(false);
			auto* weapon = obj ? obj->As<RE::TESObjectWEAP>() : nullptr;
			if (!weapon) return Hand::Free;
			return IsTwoHandedLike(weapon) ? Hand::TwoHanded : Hand::OneHanded;
		}

		// Dual wielding: a ONE-handed weapon sits in the left hand. Putting a torch there means two things
		// fighting over one hand (the engine's equipment data and the 3D loader disagree), which is exactly
		// what we saw crash. We never put a torch on such a follower.
		bool IsDualWielding(RE::Actor* a_actor)
		{
			auto* left = a_actor->GetEquippedObject(true);
			auto* weapon = left ? left->As<RE::TESObjectWEAP>() : nullptr;
			return weapon && !IsTwoHandedLike(weapon);
		}

		bool IsArmed(RE::Actor* a_actor)
		{
			if (a_actor->IsInCombat()) return true;
			const auto* st = a_actor->AsActorState();
			return st && st->IsWeaponDrawn();
		}

		// The engine builds an actor's 3D in a background thread. Until the 3D and the biped exist,
		// equipment must not be touched.
		bool Has3DReady(RE::Actor* a_actor)
		{
			return a_actor->Get3D() != nullptr && static_cast<bool>(a_actor->GetBiped());
		}

		// "Follower-like": anyone following / commanded by the player, regardless of framework.
		// We do not depend on any single framework: we use signals that ALL of them set at
		// engine level (teammate flag, follower faction, follow package).
		bool IsFollowerLike(RE::Actor* a_actor)
		{
			const auto& cfg = Settings::Get();

			if (cfg.includeTeammates && a_actor->IsPlayerTeammate()) {
				return true;
			}
			if (cfg.includeFollowerFaction) {
				if (auto* f = RE::TESForm::LookupByID<RE::TESFaction>(CURRENT_FOLLOWER_FACTION); f && a_actor->IsInFaction(f)) {
					return true;
				}
			}
			for (const auto id : cfg.extraFactionIDs) {
				if (auto* f = RE::TESForm::LookupByID<RE::TESFaction>(id); f && a_actor->IsInFaction(f)) {
					return true;
				}
			}
			if (cfg.includeFollowPackage) {
				const auto* pkg = a_actor->GetCurrentPackage();
				if (pkg && pkg->packData.packType.get() == RE::PACKAGE_TYPE::kFollow) {
					return true;
				}
			}
			return false;
		}

		bool IsSubject(RE::Actor* a_actor, RE::PlayerCharacter* a_player)
		{
			if (!a_actor || a_actor == a_player || a_actor->IsDead() || a_actor->IsDisabled() || !a_actor->Is3DLoaded()) {
				return false;
			}
			if (a_actor->IsChild()) {
				return false;
			}

			// Races that cannot use torches at all (animals, dragons, automatons, ...).
			if (const auto* race = a_actor->GetRace(); race && !race->validEquipTypes.any(RE::TESRace::EquipmentFlag::kTorch)) {
				return false;
			}

			const auto& cfg = Settings::Get();
			for (const auto& kw : cfg.excludeKeywords) {
				if (a_actor->HasKeywordByEditorID(kw)) {
					return false;
				}
			}

			// Distance: interiors require the same cell; exteriors just need to be within the radius.
			auto* pc = a_player->GetParentCell();
			auto* ac = a_actor->GetParentCell();
			if (!pc || !ac) {
				return false;
			}
			if ((pc->IsInteriorCell() || ac->IsInteriorCell()) && pc != ac) {
				return false;
			}
			const float r2 = cfg.followerRadius * cfg.followerRadius;
			if (a_actor->GetPosition().GetSquaredDistance(a_player->GetPosition()) > r2) {
				return false;
			}

			return IsFollowerLike(a_actor);
		}

		// Situations in which we leave the actor completely alone (animation/state reasons, not hand reasons).
		std::string HardBusy(RE::Actor* a)
		{
			if (a->IsOnMount()) return "busy (mounted)";
			if (a->IsInRagdollState() || a->IsInKillMove()) return "busy (animation)";
			if (Settings::Get().skipSneaking && a->IsSneaking()) return "busy (sneaking)";
			if (const auto* st = a->AsActorState()) {
				if (st->IsSwimming()) return "busy (swimming)";
				if (st->IsBleedingOut()) return "busy (bleedout)";
				if (st->IsFlying()) return "busy (flying)";
				if (st->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal) return "busy (furniture)";
			}
			return {};
		}

		// Per-follower rule chosen by the player.
		Mode ModeOf(RE::Actor* a)
		{
			const auto* base = a->GetActorBase();
			if (!base) return Mode::Automatic;
			const auto& cfg = Settings::Get();
			if (cfg.ignoredActorIDs.contains(base->GetFormID())) return Mode::Ignore;
			if (cfg.neverTorchActorIDs.contains(base->GetFormID())) return Mode::Never;
			return Mode::Automatic;
		}

		// ------------------------------------------------------------------
		// Engine torch logic: hold / release
		// ------------------------------------------------------------------
		// The engine re-evaluates "should this NPC hold a torch?" every few seconds. For a follower on whom
		// it keeps equipping a torch in a FORBID zone, we push that timer far into the future (and set it
		// back to 0 as soon as we stop). It is used ONLY for such followers, never as a general measure.
		void SetEngineTimer(RE::Actor* a, bool a_hold)
		{
			auto* proc = a->GetActorRuntimeData().currentProcess;
			if (!proc || !proc->middleHigh) return;
			proc->SetTorchEvaluationTimer(a_hold ? HOLD_VALUE : 0.0f);
		}

		void SetHold(RE::Actor* a, Local& a_loc, bool a_want)
		{
			const auto now = Clock::now();
			if (a_want) {
				if (!a_loc.holding || now - a_loc.holdStamp > 30s) {
					const bool first = !a_loc.holding;
					SetEngineTimer(a, true);
					a_loc.holding = true;
					a_loc.holdStamp = now;
					if (first) {
						std::scoped_lock l{ g_lock };
						auto&            sh = g_shared[a->GetFormID()];
						sh.holdActive = true;
						sh.holdSince = now;
					}
				}
			} else if (a_loc.holding) {
				SetEngineTimer(a, false);
				a_loc.holding = false;
				std::scoped_lock l{ g_lock };
				g_shared[a->GetFormID()].holdActive = false;
			}
		}

		void ReleaseHolds(const std::vector<RE::FormID>* a_keep)
		{
			for (auto it = g_local.begin(); it != g_local.end();) {
				const bool keep = a_keep && std::find(a_keep->begin(), a_keep->end(), it->first) != a_keep->end();
				if (!keep) {
					if (it->second.holding) {
						if (auto* a = RE::TESForm::LookupByID<RE::Actor>(it->first)) {
							SetEngineTimer(a, false);
						}
						std::scoped_lock l{ g_lock };
						g_shared[it->first].holdActive = false;
					}
					it = g_local.erase(it);
				} else {
					++it;
				}
			}
		}

		// ------------------------------------------------------------------
		// Actions. queueEquip is false on purpose: a "queued" equip can be carried out much later,
		// possibly while the actor's 3D is being rebuilt in the background. If the engine cannot do it
		// right now it simply does not, and the next cycle tries again.
		// ------------------------------------------------------------------
		void DoForbid(RE::Actor* a, Local& a_loc)
		{
			if (a->IsInRagdollState() || a->IsInKillMove() || !Has3DReady(a)) return;
			auto* torch = HeldTorch(a);
			if (!torch) {
				a_loc.unequipFails = 0;
				return;
			}

			const auto now = Clock::now();
			if (now < a_loc.stubbornUntil || now - a_loc.lastUnequip < UNEQUIP_COOLDOWN) return;

			// If the torch is still there after several attempts, something keeps putting it back:
			// do not hammer the actor, try again after a pause.
			if (now - a_loc.unequipWindow > 30s) {
				a_loc.unequipWindow = now;
				a_loc.unequipFails = 0;
			}
			if (++a_loc.unequipFails > 6) {
				a_loc.stubbornUntil = now + 30s;
				logger::warn("Actor {:08X} keeps the torch after repeated attempts to remove it; pausing for 30 s", a->GetFormID());
				return;
			}

			if (auto* mgr = RE::ActorEquipManager::GetSingleton()) {
				logger::debug("FORBID: {} ({:08X}) puts the torch away", a->GetName(), a->GetFormID());
				a_loc.lastUnequip = now;
				// applyNow = true: update the 3D and animation together with the data.
				mgr->UnequipObject(a, torch, nullptr, 1, nullptr, false, false, false, true);
				// Our own removal must not be mistaken for "the combat AI took the left hand".
				a_loc.hadTorch = false;
				a_loc.suppressLockUntil = now + 3s;
			}
		}

		// Returns true if an equip call was actually made. a_why explains why not.
		bool DoForce(RE::Actor* a, Local& a_loc, bool a_armed, std::string& a_why)
		{
			if (!Has3DReady(a)) return false;
			if (HeldTorch(a)) return false;  // already holding one

			const auto& cfg = Settings::Get();
			const auto  now = Clock::now();
			const bool  leftEmpty = a->GetEquippedObject(true) == nullptr;

			if (a_armed) {
				// Combat rule: only fill an EMPTY left hand. We never displace a shield, a spell or an
				// off-hand weapon the combat AI picked, so the two can never tug at each other.
				if (!leftEmpty || a_loc.combatLocked || now - a_loc.lastEquipChange < ARMED_EQUIP_COOLDOWN) return false;
			} else {
				if (!cfg.forceOverOffhand && !leftEmpty) return false;
				if (now - a_loc.lastEquipChange < EQUIP_COOLDOWN) return false;
			}

			auto* torch = FindTorch(a);
			if (!torch) {
				a_why = "no torch in inventory";
				return false;
			}
			if (auto* mgr = RE::ActorEquipManager::GetSingleton()) {
				logger::debug("FORCE: {} ({:08X}) takes out a torch{}", a->GetName(), a->GetFormID(), a_armed ? " (armed)" : "");
				a_loc.lastEquipChange = now;
				mgr->EquipObject(a, torch, nullptr, 1, nullptr, false, false, true, false);
				return true;
			}
			return false;
		}

		// ------------------------------------------------------------------
		// "Stuck torch": the equipment data says no torch, but the 3D still shows one. This happens when the
		// torch was unequipped (by the engine or by us) while the actor's 3D was being rebuilt, e.g. on the way
		// out of a cave. Looking only at the data would never notice it, so we also look at the biped.
		// ------------------------------------------------------------------
		bool BipedShowsTorch(RE::Actor* a)
		{
			if (!Has3DReady(a)) return false;
			const auto& biped = a->GetBiped();
			for (std::size_t i = 0; i < static_cast<std::size_t>(RE::BIPED_OBJECTS::kTotal); ++i) {
				auto* item = biped->objects[i].item;
				auto* light = item ? item->As<RE::TESObjectLIGH>() : nullptr;
				if (light && light->CanBeCarried()) return true;
			}
			return false;
		}

		void Refresh3D(RE::Actor* a)
		{
			if (auto* proc = a->GetActorRuntimeData().currentProcess; proc && proc->middleHigh) {
				proc->Set3DUpdateFlag(RE::RESET_3D_FLAGS::kModel);
				proc->Update3DModel(a);
			}
		}

		void ResetRepair(Local& a_loc)
		{
			a_loc.ghostCycles = 0;
			a_loc.repairStage = 0;
		}

		// Escalating repair, one step per cycle: (1) refresh the 3D model, (2) equip the torch again,
		// (3) take it off properly so data, 3D, light and animation agree. Returns a note for the status table.
		std::string RepairStuckTorch(RE::Actor* a, Local& a_loc)
		{
			const auto now = Clock::now();
			if (now < a_loc.nextRepair) return "fixing stuck torch";
			auto* mgr = RE::ActorEquipManager::GetSingleton();
			if (!mgr) return {};

			if (a_loc.repairStage == 2) {  // we re-equipped it last cycle: now remove it cleanly
				if (auto* torch = HeldTorch(a)) {
					mgr->UnequipObject(a, torch, nullptr, 1, nullptr, false, false, false, true);
				}
				Refresh3D(a);
				a_loc.repairStage = 3;
				a_loc.manualFix = false;
				a_loc.nextRepair = now + 2s;
				return "fixing stuck torch";
			}

			const bool ghost = !HeldTorch(a) && BipedShowsTorch(a);
			if (!ghost && !a_loc.manualFix) {
				if (a_loc.repairStage != 0) logger::info("Stuck torch on {} ({:08X}) is fixed.", a->GetName(), a->GetFormID());
				ResetRepair(a_loc);
				return {};
			}
			if (!a_loc.manualFix && ++a_loc.ghostCycles < 2) return {};  // may just not have been applied yet

			switch (a_loc.repairStage) {
			case 0: {
				std::int32_t leftType = -1;
				a->GetGraphVariableInt("iLeftHandType", leftType);
				logger::info("Stuck torch on {} ({:08X}): refreshing 3D (manual={}, iLeftHandType={}).", a->GetName(), a->GetFormID(), a_loc.manualFix, leftType);
				Refresh3D(a);
				a_loc.repairStage = 1;
				a_loc.nextRepair = now + 2s;
				break;
			}
			case 1: {
				auto* torch = IsDualWielding(a) ? nullptr : FindTorch(a);
				if (!torch) {
					a_loc.repairStage = 3;
					a_loc.manualFix = false;
					a_loc.nextRepair = now;
					break;
				}
				logger::info("Stuck torch on {} ({:08X}): re-equipping once to resynchronize.", a->GetName(), a->GetFormID());
				{
					std::scoped_lock l{ g_lock };
					g_shared[a->GetFormID()].ignoreEquipUntil = now + 4s;
				}
				if (!HeldTorch(a)) mgr->EquipObject(a, torch, nullptr, 1, nullptr, false, false, false, true);
				a_loc.repairStage = 2;
				a_loc.nextRepair = now + 500ms;
				break;
			}
			default:
				logger::warn("Stuck torch on {} ({:08X}) could not be fixed; trying again in 30 s.", a->GetName(), a->GetFormID());
				ResetRepair(a_loc);
				a_loc.manualFix = false;
				a_loc.nextRepair = now + 30s;
				return "stuck torch: could not fix";
			}
			return "fixing stuck torch";
		}

		void StoreSnapshot(Snapshot a_snap)
		{
			std::scoped_lock l{ g_snapLock };
			g_snapshot = std::move(a_snap);
		}

		// Per-actor evaluation up to (but not including) the torch limit.
		Work Evaluate(RE::Actor* a, RE::PlayerCharacter* a_player, bool a_apply)
		{
			const auto& cfg = Settings::Get();
			const auto  now = Clock::now();

			Work w;
			w.id = a->GetFormID();
			w.actor = a;
			w.zone = Zone::Evaluate(a->GetParentCell(), a->GetCurrentLocation());
			w.dist = std::sqrt(a->GetPosition().GetSquaredDistance(a_player->GetPosition()));
			w.effective = w.zone.verdict;
			w.armed = IsArmed(a);
			w.mode = ModeOf(a);
			if (const auto* base = a->GetActorBase()) w.baseSpec = MakeSpec(base);

			auto& loc = g_local[w.id];

			// ---- Disturbance detection: first sighting, new cell, or teleport. Each one means the engine is
			// (re)building this actor's 3D, so equipment is off limits for a few seconds.
			{
				// Exterior grid cells change constantly while walking and do not rebuild the actor. Only a different
				// interior, a change between interior and exterior, or another worldspace counts.
				const auto   cellId = AreaKey(a);
				const auto   pos = a->GetPosition();
				const bool   moved = loc.seen && loc.lastPos.GetSquaredDistance(pos) > TELEPORT_DISTANCE * TELEPORT_DISTANCE;
				if (!loc.seen || cellId != loc.lastCell || moved) {
					ResetRepair(loc);
					loc.settleUntil = now + std::chrono::milliseconds(static_cast<int>(cfg.settleSeconds * 1000.0f));
					if (loc.holding) SetHold(a, loc, false);
				}
				loc.seen = true;
				loc.lastCell = cellId;
				loc.lastPos = pos;
			}

			// ---- Hands off: never touched, whatever happens.
			if (w.mode == Mode::Ignore) {
				w.ignored = true;
				w.effective = Verdict::Neutral;
				w.note = "hands off (your setting)";
				return w;
			}

			w.settling = now < loc.settleUntil || GlobalSettling() || !Has3DReady(a);
			if (w.settling) {
				w.note = "settling after loading / teleport";
				return w;
			}

			const bool holding = HeldTorch(a) != nullptr;

			// Combat bookkeeping: if we saw a torch last cycle, we did not remove it, and now it is gone
			// while armed, the combat AI took the left hand. Leave it alone until combat ends.
			if (a_apply) {
				if (w.armed) {
					if (loc.hadTorch && !holding && now > loc.suppressLockUntil) loc.combatLocked = true;
				} else {
					loc.combatLocked = false;
				}
				loc.hadTorch = holding;
			}

			if (g_manualOff) {
				w.effective = Verdict::Forbid;
				w.note = "manual: all torches off";
				return w;
			}
			if (w.mode == Mode::Never) {
				w.effective = Verdict::Forbid;
				w.note = "never uses a torch (your setting)";
				return w;
			}
			if (w.zone.verdict != Verdict::Force) {
				return w;  // FORBID / NEUTRAL zones need no further checks
			}

			// FORCE zone: can this follower actually carry a torch right now?
			if (auto busy = HardBusy(a); !busy.empty()) {
				w.effective = Verdict::Neutral;
				w.note = std::move(busy);
			} else if (w.armed && RightHand(a) == Hand::TwoHanded) {
				w.effective = Verdict::Forbid;
				w.note = "two-handed weapon / bow";
			} else if (!holding && IsDualWielding(a)) {
				w.effective = Verdict::Neutral;
				w.note = "dual wielding (left hand holds a weapon)";
			} else if (w.armed && !cfg.allowTorchInCombat) {
				w.effective = Verdict::Forbid;
				w.note = "combat";
			} else if (w.armed && !holding && (a->GetEquippedObject(true) != nullptr || loc.combatLocked)) {
				w.effective = Verdict::Neutral;
				w.note = "combat: hands in use";
			} else {
				w.eligible = true;
			}
			return w;
		}

		// Choose which eligible followers may hold a torch: the closest ones, with stickiness so the
		// bearer does not change every cycle.
		void SelectBearers(std::vector<Work>& a_works)
		{
			const auto& cfg = Settings::Get();
			const std::size_t maxN = cfg.maxTorchFollowers <= 0 ? a_works.size() : static_cast<std::size_t>(cfg.maxTorchFollowers);

			std::vector<Work*> cands;
			for (auto& w : a_works) {
				if (w.eligible) cands.push_back(&w);
			}
			auto key = [](const Work* w) {
				const auto it = g_local.find(w->id);
				const bool sticky = it != g_local.end() && it->second.selected;
				return w->dist - (sticky ? STICKY_DISTANCE : 0.0f);
			};
			std::sort(cands.begin(), cands.end(), [&](const Work* x, const Work* y) { return key(x) < key(y); });

			for (std::size_t i = 0; i < cands.size(); ++i) {
				if (i < maxN) {
					cands[i]->selected = true;
				} else {
					cands[i]->effective = Verdict::Forbid;
					cands[i]->note = std::format("torch limit ({})", cfg.maxTorchFollowers);
				}
			}
		}

		FollowerInfo Apply(Work& w, bool a_apply)
		{
			const auto& cfg = Settings::Get();
			auto*       a = w.actor;
			auto&       loc = g_local[w.id];
			const auto  now = Clock::now();

			FollowerInfo info;
			info.name = a->GetName() ? a->GetName() : "?";
			info.id = w.id;
			info.baseSpec = w.baseSpec;
			info.mode = w.mode;
			info.verdict = w.effective;
			info.note = w.note;

			// What the equip-event thread may do for this actor: only react while we are really managing it.
			Clock::time_point forceBackoff{};
			bool              glitching = false;
			{
				std::scoped_lock l{ g_lock };
				auto&            sh = g_shared[w.id];
				sh.verdict = (w.settling || w.ignored) ? Verdict::Neutral : w.effective;
				forceBackoff = sh.forceBackoffUntil;
				glitching = now - sh.windowStart <= 20s && sh.reverts >= 2;
			}

			if (a_apply) {
				// Hands off, or the engine is (re)building this actor: no equipment calls, no timer holds.
				if (w.ignored || w.settling) {
					SetHold(a, loc, false);
					info.holdingTorch = HeldTorch(a) != nullptr;
					return info;
				}

				loc.selected = w.selected;
				if (g_fixRequested) loc.manualFix = true;

				// A stuck torch takes precedence over the normal action (not while the actor is busy).
				const bool repair = w.effective != Verdict::Force && HardBusy(a).empty() &&
				                    (loc.repairStage != 0 || loc.manualFix || (!HeldTorch(a) && BipedShowsTorch(a)));
				if (w.effective == Verdict::Force) {
					ResetRepair(loc);
					loc.manualFix = false;
				}
				if (repair) {
					if (auto note = RepairStuckTorch(a, loc); !note.empty()) info.note = std::move(note);
				} else {
				switch (w.effective) {
				case Verdict::Forbid:
					DoForbid(a, loc);  // always allowed: taking a torch away is never blocked by a back-off
					break;
				case Verdict::Force:
					if (w.selected && !HeldTorch(a)) {
						if (now < forceBackoff) {
							info.note = "backing off (the torch keeps disappearing)";
						} else {
							std::string why;
							if (DoForce(a, loc, w.armed, why)) {
								// Fight detection: if the torch we equip keeps vanishing, stop for a while.
								if (now - loc.forceWindow > 60s) {
									loc.forceWindow = now;
									loc.forceEquips = 0;
								}
								if (++loc.forceEquips > 4) {
									std::scoped_lock l{ g_lock };
									g_shared[w.id].forceBackoffUntil = now + 120s;
									logger::warn("Actor {:08X} keeps losing its torch in a FORCE zone; not equipping for 120 s", w.id);
								}
							} else if (!why.empty()) {
								info.note = why;
							}
						}
					}
					break;
				default:
					break;
				}
				}

				// Pause the engine's own torch logic ONLY for a follower on whom it demonstrably keeps
				// equipping a torch although it is forbidden.
				const bool wantHold = cfg.holdEngineEvaluation && !g_holdDisabled && w.effective == Verdict::Forbid && glitching;
				SetHold(a, loc, wantHold);
			}

			info.holdingTorch = HeldTorch(a) != nullptr;
			info.visualOnly = !info.holdingTorch && !w.settling && BipedShowsTorch(a);
			return info;
		}

		std::string NameOfSpec(const std::string& a_spec)
		{
			const auto id = Settings::ResolveSpec(a_spec);
			if (id != 0) {
				if (const auto* f = RE::TESForm::LookupByID(id); f && f->GetName() && *f->GetName()) {
					return f->GetName();
				}
			}
			return "(not loaded)";
		}
	}

	// ---------------------------------------------------------------- lifecycle
	void Init()
	{
		ReloadSettingsFromIni();
	}

	void Reset()
	{
		{
			std::scoped_lock l{ g_lock };
			g_shared.clear();
		}
		g_local.clear();  // a new game/load resets the actors' AI processes anyway
		g_holdDisabled = false;
		g_holdFailures = 0;
		g_manualOff = false;
		// Everything is being (re)built right now: stay away from equipment for a while.
		ExtendGlobalSettle(std::max(Settings::Get().settleSeconds * 1.5f, 8.0f));
	}

	int PollMs()
	{
		return g_pollMs.load();
	}

	void ReloadSettingsFromIni()
	{
		const bool existed = Settings::LoadFromIni();
		Settings::Resolve();
		Settings::ApplyLogLevel();
		Zone::Invalidate();
		g_pollMs = Settings::Get().pollMs;
		if (!existed) {
			Settings::Get().Save();  // create a commented default INI on first run
		}
	}

	void ApplySettings(Settings a_new, bool a_save)
	{
		Settings::Replace(std::move(a_new));
		Settings::Resolve();
		Settings::ApplyLogLevel();
		Zone::Invalidate();
		g_pollMs = Settings::Get().pollMs;
		if (a_save) {
			Settings::Get().Save();
		}
		logger::info("Settings applied{}", a_save ? " and saved" : "");
	}

	// ------------------------------------------------------- manual "all off" switch
	bool IsManualOff()
	{
		return g_manualOff.load();
	}

	void SetManualOff(bool a_off)
	{
		SKSE::GetTaskInterface()->AddTask([a_off]() {
			g_manualOff = a_off;
			RE::SendHUDMessage::ShowHUDMessage(a_off ? "Follower torches: OFF (manual)" : "Follower torches: automatic");
			logger::info("Manual override: follower torches {}", a_off ? "OFF" : "automatic");
		});
	}

	void ToggleManualOff()
	{
		SKSE::GetTaskInterface()->AddTask([]() {
			const bool off = !g_manualOff.load();
			g_manualOff = off;
			RE::SendHUDMessage::ShowHUDMessage(off ? "Follower torches: OFF (manual)" : "Follower torches: automatic");
			logger::info("Manual override: follower torches {}", off ? "OFF" : "automatic");
		});
	}

	void RequestFix()
	{
		g_fixRequested = true;
		logger::info("Manual 'fix stuck torches' requested.");
	}

	// ------------------------------------------------------------------ update
	void Update()
	{
		const auto& cfg = Settings::Get();

		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !player->Is3DLoaded() || !player->GetParentCell()) return;

		auto*      ui = RE::UI::GetSingleton();
		const bool paused = ui && ui->GameIsPaused();  // menu open / loading / dialogue
		auto*      cell = player->GetParentCell();

		// A new cell for the player means followers are being (re)built too.
		{
			static RE::FormID lastPlayerArea = 0;
			if (const auto area = AreaKey(player); area != lastPlayerArea) {
				lastPlayerArea = area;
				ExtendGlobalSettle(cfg.settleSeconds);
			}
		}

		// Player's own cell (for diagnostics and the optional on-screen notification).
		Snapshot snap;
		snap.valid = true;
		snap.enabled = cfg.enabled;
		snap.manualOff = g_manualOff.load();
		snap.zone = Zone::Evaluate(cell, player->GetCurrentLocation());
		snap.cellName = cell->GetName() ? cell->GetName() : "";
		snap.cellID = cell->GetFormID();
		snap.cellSpec = MakeSpec(cell);
		if (auto* loc = cell->GetLocation() ? cell->GetLocation() : player->GetCurrentLocation()) {
			snap.locationName = loc->GetName() ? loc->GetName() : "";
			snap.locationSpec = MakeSpec(loc);
		}
		for (const auto& spec : cfg.neverTorchActors) snap.rules.push_back({ NameOfSpec(spec), spec, Mode::Never });
		for (const auto& spec : cfg.ignoredActors) snap.rules.push_back({ NameOfSpec(spec), spec, Mode::Ignore });

		if (!cfg.enabled || g_holdDisabled) {
			if (!cfg.enabled) {
				ReleaseHolds(nullptr);
				StoreSnapshot(std::move(snap));
				return;
			}
			// Hold feature switched itself off: hand the engine back its torch logic.
			for (auto& [id, loc] : g_local) {
				if (loc.holding) {
					if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id)) SetEngineTimer(a, false);
					loc.holding = false;
					std::scoped_lock l{ g_lock };
					g_shared[id].holdActive = false;
				}
			}
		}

		// Collect first, process afterwards (never change equipment while iterating the actor list).
		std::vector<RE::FormID> ids;
		if (auto* lists = RE::ProcessLists::GetSingleton()) {
			lists->ForEachHighActor([&](RE::Actor* a) {
				if (IsSubject(a, player)) ids.push_back(a->GetFormID());
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}

		if (cfg.debugNotify) {
			static RE::FormID lastCell = 0;
			static Verdict    lastVerdict = Verdict::Neutral;
			if (snap.cellID != lastCell || snap.zone.verdict != lastVerdict) {
				lastCell = snap.cellID;
				lastVerdict = snap.zone.verdict;
				const auto msg = std::format("[AFT] {} - {}", Zone::ToString(snap.zone.verdict), snap.zone.reason);
				RE::SendHUDMessage::ShowHUDMessage(msg.c_str());
			}
		}

		// While paused we only refresh diagnostics and do not touch equipment.
		const bool apply = !paused;

		// Pass 1: evaluate everyone. Pass 2: pick the torch bearers. Pass 3: apply.
		std::vector<Work> works;
		works.reserve(ids.size());
		for (const auto id : ids) {
			if (auto* a = RE::TESForm::LookupByID<RE::Actor>(id)) {
				works.push_back(Evaluate(a, player, apply));
			}
		}
		SelectBearers(works);
		for (auto& w : works) {
			snap.followers.push_back(Apply(w, apply));
		}
		StoreSnapshot(std::move(snap));

		if (apply) {
			g_fixRequested = false;  // every current follower has picked the request up
			// Drop state (and release engine holds) for actors that are no longer relevant.
			ReleaseHolds(&ids);
			std::scoped_lock l{ g_lock };
			std::erase_if(g_shared, [&](const auto& kv) {
				return std::find(ids.begin(), ids.end(), kv.first) == ids.end();
			});
		}
	}

	// Called when an actor equips a torch (engine event). In FORBID zones we take it off again
	// right away instead of waiting for the next cycle.
	void OnTorchEquipped(RE::FormID a_actorID)
	{
		{
			std::scoped_lock l{ g_lock };
			const auto       it = g_shared.find(a_actorID);
			if (it == g_shared.end() || it->second.verdict != Verdict::Forbid) return;

			auto&      sh = it->second;
			const auto now = Clock::now();
			if (now < sh.forbidBackoffUntil || now < sh.ignoreEquipUntil) return;

			// If the engine equips a torch although we are holding its evaluation, the hold does not work
			// on this setup (or something else equips torches). After a few such failures we switch the
			// hold feature off for the session and fall back to reacting after the fact.
			if (sh.holdActive && now - sh.holdSince > 3s) {
				if (now - g_holdFailWindow > 30s) {
					g_holdFailWindow = now;
					g_holdFailures = 0;
				}
				if (++g_holdFailures >= 4 && !g_holdDisabled.exchange(true)) {
					logger::warn("Holding the engine's torch evaluation does not stop torch equips here; disabling it for this session.");
				}
			}

			// "Tug of war" detection: the engine or another mod keeps equipping the torch.
			if (now - sh.windowStart > 20s) {
				sh.windowStart = now;
				sh.reverts = 0;
			}
			if (++sh.reverts > 4) {
				sh.forbidBackoffUntil = now + 60s;
				logger::warn("Actor {:08X} keeps equipping a torch in a FORBID zone; not reacting immediately for 60 s (another mod managing torches?)", a_actorID);
				return;
			}
		}

		SKSE::GetTaskInterface()->AddTask([a_actorID]() {
			if (GlobalSettling()) return;  // the periodic cycle will handle it once things have settled
			const auto it = g_local.find(a_actorID);
			if (it != g_local.end() && Clock::now() < it->second.settleUntil) return;
			if (auto* a = RE::TESForm::LookupByID<RE::Actor>(a_actorID)) {
				DoForbid(a, g_local[a_actorID]);
			}
		});
	}

	Snapshot GetSnapshot()
	{
		std::scoped_lock l{ g_snapLock };
		return g_snapshot;
	}
}
