#include "Menu.h"

#include "Settings.h"
#include "Torch.h"
#include "Zone.h"

// SKSE Menu Framework client SDK (header-only, MIT; git submodule lib/skse-mcp).
// Keep this include inside THIS .cpp only: its ImGui declarations can clash with other
// ImGui headers if they end up in the same translation unit.
#include <SKSEMCP/SKSEMenuFramework.hpp>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

// The menu only exposes the settings that make sense to a player. Technical ones (word lists, location
// type keywords, model prefixes, manual overrides by FormID, follower detection) live in the INI.
namespace Menu
{
	namespace
	{
		using ListMember = std::vector<std::string> Settings::*;
		using ImVec4 = ImGuiMCP::ImVec4;

		constexpr const char* kSection = "Adaptive Follower Torch";

		// -----------------------------------------------------------------------------
		// The menu runs on the RENDER thread, the game logic on the MAIN thread.
		// So the menu never edits live settings: it edits a private draft, and "Apply"
		// posts a copy of that draft to the main thread (Torch::ApplySettings).
		// -----------------------------------------------------------------------------
		Settings         g_draft;
		bool             g_draftReady = false;
		bool             g_dirty = false;
		std::string      g_status;
		std::atomic_bool g_resync{ false };  // set by main-thread tasks when the draft must be reloaded

		// ------------------------------------------------------------------ hotkey keys
		// Key table: display name, DirectInput scan code (what the game reports), ImGui key (what the
		// menu sees while capturing), and whether it is a modifier key.
		struct KeyDef
		{
			const char* name;
			int         dik;
			int         ik;
			bool        modifier;
		};

#define KD(n, dik, ik) { n, dik, static_cast<int>(ImGuiMCP::ik), false }
#define KM(n, dik, ik) { n, dik, static_cast<int>(ImGuiMCP::ik), true }
		const std::vector<KeyDef>& Keys()
		{
			// Modifiers first (Ctrl and Alt before Shift, so a held Ctrl wins when several are down).
			static const std::vector<KeyDef> keys = {
				KM("Left Ctrl", 0x1D, ImGuiKey_LeftCtrl), KM("Right Ctrl", 0x9D, ImGuiKey_RightCtrl),
				KM("Left Alt", 0x38, ImGuiKey_LeftAlt), KM("Right Alt", 0xB8, ImGuiKey_RightAlt),
				KM("Left Shift", 0x2A, ImGuiKey_LeftShift), KM("Right Shift", 0x36, ImGuiKey_RightShift),
				KD("A", 0x1E, ImGuiKey_A), KD("B", 0x30, ImGuiKey_B), KD("C", 0x2E, ImGuiKey_C), KD("D", 0x20, ImGuiKey_D),
				KD("E", 0x12, ImGuiKey_E), KD("F", 0x21, ImGuiKey_F), KD("G", 0x22, ImGuiKey_G), KD("H", 0x23, ImGuiKey_H),
				KD("I", 0x17, ImGuiKey_I), KD("J", 0x24, ImGuiKey_J), KD("K", 0x25, ImGuiKey_K), KD("L", 0x26, ImGuiKey_L),
				KD("M", 0x32, ImGuiKey_M), KD("N", 0x31, ImGuiKey_N), KD("O", 0x18, ImGuiKey_O), KD("P", 0x19, ImGuiKey_P),
				KD("Q", 0x10, ImGuiKey_Q), KD("R", 0x13, ImGuiKey_R), KD("S", 0x1F, ImGuiKey_S), KD("T", 0x14, ImGuiKey_T),
				KD("U", 0x16, ImGuiKey_U), KD("V", 0x2F, ImGuiKey_V), KD("W", 0x11, ImGuiKey_W), KD("X", 0x2D, ImGuiKey_X),
				KD("Y", 0x15, ImGuiKey_Y), KD("Z", 0x2C, ImGuiKey_Z),
				KD("1", 0x02, ImGuiKey_1), KD("2", 0x03, ImGuiKey_2), KD("3", 0x04, ImGuiKey_3), KD("4", 0x05, ImGuiKey_4),
				KD("5", 0x06, ImGuiKey_5), KD("6", 0x07, ImGuiKey_6), KD("7", 0x08, ImGuiKey_7), KD("8", 0x09, ImGuiKey_8),
				KD("9", 0x0A, ImGuiKey_9), KD("0", 0x0B, ImGuiKey_0),
				KD("F1", 0x3B, ImGuiKey_F1), KD("F2", 0x3C, ImGuiKey_F2), KD("F3", 0x3D, ImGuiKey_F3), KD("F4", 0x3E, ImGuiKey_F4),
				KD("F5", 0x3F, ImGuiKey_F5), KD("F6", 0x40, ImGuiKey_F6), KD("F7", 0x41, ImGuiKey_F7), KD("F8", 0x42, ImGuiKey_F8),
				KD("F9", 0x43, ImGuiKey_F9), KD("F10", 0x44, ImGuiKey_F10), KD("F11", 0x57, ImGuiKey_F11), KD("F12", 0x58, ImGuiKey_F12),
				KD("Up", 0xC8, ImGuiKey_UpArrow), KD("Down", 0xD0, ImGuiKey_DownArrow), KD("Left", 0xCB, ImGuiKey_LeftArrow), KD("Right", 0xCD, ImGuiKey_RightArrow),
				KD("Home", 0xC7, ImGuiKey_Home), KD("End", 0xCF, ImGuiKey_End), KD("Page Up", 0xC9, ImGuiKey_PageUp), KD("Page Down", 0xD1, ImGuiKey_PageDown),
				KD("Insert", 0xD2, ImGuiKey_Insert), KD("Delete", 0xD3, ImGuiKey_Delete),
				KD("Keypad 0", 0x52, ImGuiKey_Keypad0), KD("Keypad 1", 0x4F, ImGuiKey_Keypad1), KD("Keypad 2", 0x50, ImGuiKey_Keypad2),
				KD("Keypad 3", 0x51, ImGuiKey_Keypad3), KD("Keypad 4", 0x4B, ImGuiKey_Keypad4), KD("Keypad 5", 0x4C, ImGuiKey_Keypad5),
				KD("Keypad 6", 0x4D, ImGuiKey_Keypad6), KD("Keypad 7", 0x47, ImGuiKey_Keypad7), KD("Keypad 8", 0x48, ImGuiKey_Keypad8),
				KD("Keypad 9", 0x49, ImGuiKey_Keypad9), KD("Keypad .", 0x53, ImGuiKey_KeypadDecimal), KD("Keypad /", 0xB5, ImGuiKey_KeypadDivide),
				KD("Keypad *", 0x37, ImGuiKey_KeypadMultiply), KD("Keypad -", 0x4A, ImGuiKey_KeypadSubtract), KD("Keypad +", 0x4E, ImGuiKey_KeypadAdd),
				KD("Keypad Enter", 0x9C, ImGuiKey_KeypadEnter),
				KD("` (tilde)", 0x29, ImGuiKey_GraveAccent), KD("-", 0x0C, ImGuiKey_Minus), KD("=", 0x0D, ImGuiKey_Equal),
				KD("[", 0x1A, ImGuiKey_LeftBracket), KD("]", 0x1B, ImGuiKey_RightBracket), KD("\\", 0x2B, ImGuiKey_Backslash),
				KD(";", 0x27, ImGuiKey_Semicolon), KD("'", 0x28, ImGuiKey_Apostrophe), KD(",", 0x33, ImGuiKey_Comma),
				KD(".", 0x34, ImGuiKey_Period), KD("/", 0x35, ImGuiKey_Slash),
				KD("Tab", 0x0F, ImGuiKey_Tab), KD("Space", 0x39, ImGuiKey_Space), KD("Backspace", 0x0E, ImGuiKey_Backspace),
				KD("Enter", 0x1C, ImGuiKey_Enter), KD("Caps Lock", 0x3A, ImGuiKey_CapsLock),
			};
			return keys;
		}
#undef KD
#undef KM

		ImGuiMCP::ImGuiKey AsImGuiKey(int a_ik)
		{
			return static_cast<ImGuiMCP::ImGuiKey>(a_ik);
		}

		std::string KeyName(int a_dik)
		{
			if (a_dik == 0) return "none";
			for (const auto& k : Keys()) {
				if (k.dik == a_dik) return k.name;
			}
			return std::format("key 0x{:02X}", a_dik);
		}

		std::string HotkeyText(const Settings& a_s)
		{
			if (a_s.hotkeyKey == 0) return "not set";
			return a_s.hotkeyModifier != 0 ? std::format("{} + {}", KeyName(a_s.hotkeyModifier), KeyName(a_s.hotkeyKey)) : KeyName(a_s.hotkeyKey);
		}

		// Which modifier key is physically held right now (0 if none).
		int HeldModifier()
		{
			for (const auto& k : Keys()) {
				if (k.modifier && ImGuiMCP::IsKeyDown(AsImGuiKey(k.ik))) return k.dik;
			}
			return 0;
		}

		// ------------------------------------------------------------------ helpers
		ImVec4 VerdictColor(Zone::Verdict a_v)
		{
			switch (a_v) {
			case Zone::Verdict::Force: return { 1.00f, 0.75f, 0.20f, 1.0f };   // amber: torches ON
			case Zone::Verdict::Forbid: return { 0.90f, 0.35f, 0.35f, 1.0f };  // red: torches OFF
			default: return { 0.65f, 0.65f, 0.65f, 1.0f };                     // grey: vanilla behavior / not managed
			}
		}

		const char* VerdictText(Zone::Verdict a_v)
		{
			switch (a_v) {
			case Zone::Verdict::Force: return "TORCH ON";
			case Zone::Verdict::Forbid: return "TORCH OFF";
			default: return "VANILLA";
			}
		}

		void Tip(const char* a_text)
		{
			if (ImGuiMCP::IsItemHovered()) {
				ImGuiMCP::SetTooltip("%s", a_text);
			}
		}

		void SyncDraft()
		{
			if (!g_draftReady || g_resync.exchange(false)) {
				g_draft = Settings::Copy();
				g_draftReady = true;
				g_dirty = false;
			}
		}

		void PostApply(bool a_save)
		{
			SKSE::GetTaskInterface()->AddTask([copy = g_draft, a_save]() mutable {
				Torch::ApplySettings(std::move(copy), a_save);
			});
		}

		// Widgets that edit the draft and mark it dirty.
		void CheckboxTip(const char* a_label, bool* a_value, const char* a_tip)
		{
			if (ImGuiMCP::Checkbox(a_label, a_value)) g_dirty = true;
			Tip(a_tip);
		}

		void SliderFloatTip(const char* a_label, float* a_value, float a_min, float a_max, const char* a_fmt, const char* a_tip)
		{
			if (ImGuiMCP::SliderFloat(a_label, a_value, a_min, a_max, a_fmt)) g_dirty = true;
			Tip(a_tip);
		}

		void SliderIntTip(const char* a_label, int* a_value, int a_min, int a_max, const char* a_tip)
		{
			if (ImGuiMCP::SliderInt(a_label, a_value, a_min, a_max)) g_dirty = true;
			Tip(a_tip);
		}

		// "Defaults" resets only what this menu shows. Word lists, overrides and follower detection are kept.
		void ResetMenuSettings()
		{
			const Settings d = Settings::Defaults();
			auto&          s = g_draft;
			s.enabled = d.enabled;
			s.debugLog = d.debugLog;
			s.debugNotify = d.debugNotify;
			s.maxTorchFollowers = d.maxTorchFollowers;
			s.allowTorchInCombat = d.allowTorchInCombat;
			s.forceOverOffhand = d.forceOverOffhand;
			s.giveTorchIfMissing = d.giveTorchIfMissing;
			s.settleSeconds = d.settleSeconds;
			s.forbidInDaylight = d.forbidInDaylight;
			s.litAreaSuppress = d.litAreaSuppress;
			s.duskShiftHours = d.duskShiftHours;
			s.dawnShiftHours = d.dawnShiftHours;
			s.litLightCount = d.litLightCount;
			s.litAmbient = d.litAmbient;
			s.undecided = d.undecided;
		}

		// Shared toolbar shown at the top of every page.
		void DrawToolbar()
		{
			SyncDraft();

			if (ImGuiMCP::Button("Apply")) {
				PostApply(false);
				g_dirty = false;
				g_status = "Applied to the running game (not written to the INI yet).";
			}
			Tip("Use these settings in the running game right now. Does not write the INI.");

			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button("Apply & Save")) {
				PostApply(true);
				g_dirty = false;
				g_status = "Applied and saved to Data/SKSE/Plugins/AdaptiveFollowerTorch.ini.";
			}
			Tip("Apply and write everything to the INI so it persists across game sessions.");

			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button("Reload INI")) {
				SKSE::GetTaskInterface()->AddTask([] {
					Torch::ReloadSettingsFromIni();
					g_resync = true;
				});
				g_status = "Reloaded from the INI.";
			}
			Tip("Discard menu edits and re-read the INI file from disk (useful after editing it by hand).");

			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button("Defaults")) {
				ResetMenuSettings();
				g_dirty = true;
				g_status = "Default values loaded into the editor. Press Apply to use them.";
			}
			Tip("Reset the settings on these pages to their defaults (nothing changes until you press Apply).");

			if (g_dirty) {
				ImGuiMCP::TextColored({ 1.0f, 0.75f, 0.2f, 1.0f }, "Unsaved changes: press Apply or Apply & Save.");
			} else {
				ImGuiMCP::TextDisabled("No pending changes.");
			}
			if (!g_status.empty()) {
				ImGuiMCP::TextDisabled("%s", g_status.c_str());
			}
			ImGuiMCP::Separator();
		}

		// ---------------------------------------------------- override quick actions
		void AddUnique(std::vector<std::string>& a_list, const std::string& a_spec)
		{
			if (std::find(a_list.begin(), a_list.end(), a_spec) == a_list.end()) a_list.push_back(a_spec);
		}

		void Remove(std::vector<std::string>& a_list, const std::string& a_spec)
		{
			a_list.erase(std::remove(a_list.begin(), a_list.end(), a_spec), a_list.end());
		}

		void SetOverride(ListMember a_addTo, ListMember a_removeFrom, const std::string& a_spec, const char* a_what)
		{
			AddUnique(g_draft.*a_addTo, a_spec);
			Remove(g_draft.*a_removeFrom, a_spec);
			PostApply(false);  // takes effect immediately; press "Apply & Save" to keep it
			g_status = std::string(a_what) + " (applied; press Apply & Save to keep it after restart).";
		}

		void ClearOverrides(const Torch::Snapshot& a_snap)
		{
			for (auto member : { &Settings::forceCells, &Settings::forbidCells }) Remove(g_draft.*member, a_snap.cellSpec);
			for (auto member : { &Settings::forceLocations, &Settings::forbidLocations }) Remove(g_draft.*member, a_snap.locationSpec);
			PostApply(false);
			g_status = "Overrides for this cell/location removed (applied; press Apply & Save to keep).";
		}

		// ---------------------------------------------------- per-follower rules
		void SetFollowerMode(const std::string& a_spec, Torch::Mode a_mode, const std::string& a_name)
		{
			Remove(g_draft.neverTorchActors, a_spec);
			Remove(g_draft.ignoredActors, a_spec);
			if (a_mode == Torch::Mode::Never) AddUnique(g_draft.neverTorchActors, a_spec);
			else if (a_mode == Torch::Mode::Ignore) AddUnique(g_draft.ignoredActors, a_spec);
			PostApply(false);
			const char* what = a_mode == Torch::Mode::Never ? "never uses a torch" : (a_mode == Torch::Mode::Ignore ? "is left alone (hands off)" : "is automatic again");
			g_status = a_name + " " + what + " (applied; press Apply & Save to keep it after restart).";
		}

		const char* ModeText(Torch::Mode a_mode)
		{
			switch (a_mode) {
			case Torch::Mode::Never: return "Never use torch";
			case Torch::Mode::Ignore: return "Hands off";
			default: return "Automatic";
			}
		}

		// ----------------------------------------------------------- hotkey editing
		enum class Capture
		{
			None,
			Combo,     // press the whole combination (modifier + key)
			Key,       // press the main key only
			Modifier   // press any key to use as the modifier
		};
		Capture g_capture = Capture::None;
		double  g_captureStart = 0.0;

		void StartCapture(Capture a_mode)
		{
			g_capture = a_mode;
			g_captureStart = ImGuiMCP::GetTime();
		}

		void PollCapture()
		{
			if (g_capture == Capture::None) return;
			if (ImGuiMCP::GetTime() - g_captureStart > 10.0) {
				g_capture = Capture::None;
				g_status = "Key capture timed out.";
				return;
			}
			ImGuiMCP::TextColored({ 1.0f, 0.75f, 0.2f, 1.0f }, "Press the key now... (Esc cancels, times out after 10 s)");
			if (ImGuiMCP::IsKeyPressed(AsImGuiKey(ImGuiMCP::ImGuiKey_Escape), false)) {
				g_capture = Capture::None;
				return;
			}
			for (const auto& k : Keys()) {
				if (!ImGuiMCP::IsKeyPressed(AsImGuiKey(k.ik), false)) continue;
				if (g_capture == Capture::Combo) {
					if (k.modifier) continue;  // wait for the real key; the held modifier is read when it arrives
					g_draft.hotkeyKey = k.dik;
					g_draft.hotkeyModifier = HeldModifier();
				} else if (g_capture == Capture::Key) {
					g_draft.hotkeyKey = k.dik;
				} else {
					g_draft.hotkeyModifier = k.dik;
				}
				g_capture = Capture::None;
				g_dirty = true;
				break;
			}
		}

		// Drop-down with every supported key. a_allowNone adds a "(none)" entry.
		void KeyCombo(const char* a_label, int* a_dik, bool a_allowNone, bool a_onlyNonModifiers, const char* a_tip)
		{
			ImGuiMCP::SetNextItemWidth(220.0f);
			if (ImGuiMCP::BeginCombo(a_label, KeyName(*a_dik).c_str())) {
				if (a_allowNone && ImGuiMCP::Selectable("(none)", *a_dik == 0)) {
					*a_dik = 0;
					g_dirty = true;
				}
				for (const auto& k : Keys()) {
					if (a_onlyNonModifiers && k.modifier) continue;
					ImGuiMCP::PushID(k.dik);
					if (ImGuiMCP::Selectable(k.name, *a_dik == k.dik)) {
						*a_dik = k.dik;
						g_dirty = true;
					}
					ImGuiMCP::PopID();
				}
				ImGuiMCP::EndCombo();
			}
			Tip(a_tip);
		}

		// ------------------------------------------------------------------- pages
		void __stdcall RenderStatus()
		{
			DrawToolbar();

			const auto snap = Torch::GetSnapshot();
			if (!snap.valid) {
				ImGuiMCP::TextWrapped("No data yet. Load a save or start a game; the first evaluation happens within a second or two.");
				return;
			}
			if (!snap.enabled) {
				ImGuiMCP::TextColored({ 1.0f, 0.75f, 0.2f, 1.0f }, "The plugin is disabled (Settings > Enabled).");
			}

			ImGuiMCP::SeparatorText("All followers");
			if (snap.manualOff) {
				ImGuiMCP::TextColored({ 0.90f, 0.35f, 0.35f, 1.0f }, "Manual override: ALL follower torches are OFF.");
				if (ImGuiMCP::Button("Back to automatic")) Torch::SetManualOff(false);
			} else {
				if (ImGuiMCP::Button("Turn ALL follower torches off")) Torch::SetManualOff(true);
				Tip("Every follower puts its torch away and keeps it away until you switch back to automatic.");
			}
			ImGuiMCP::SameLine();
			ImGuiMCP::TextDisabled("Hotkey: %s", HotkeyText(g_draft).c_str());

			ImGuiMCP::SeparatorText("This area");
			ImGuiMCP::Text("%s  [%s]", snap.cellName.empty() ? "(unnamed cell)" : snap.cellName.c_str(), snap.zone.interior ? "interior" : "exterior");
			if (!snap.locationName.empty()) {
				ImGuiMCP::TextDisabled("Location: %s", snap.locationName.c_str());
			}
			ImGuiMCP::TextColored(VerdictColor(snap.zone.verdict), "%s", VerdictText(snap.zone.verdict));
			ImGuiMCP::SameLine();
			ImGuiMCP::TextWrapped("because: %s", snap.zone.reason.c_str());
			if (snap.zone.interior) {
				ImGuiMCP::TextDisabled("lights: %d   ambient: %.0f   lived-in score: %.1f", snap.zone.lights, snap.zone.ambient, snap.zone.contentScore);
			}

			ImGuiMCP::SeparatorText("Wrong here? Pin it");
			const bool hasCell = !snap.cellSpec.empty();
			const bool hasLoc = !snap.locationSpec.empty();

			ImGuiMCP::BeginDisabled(!hasCell);
			if (ImGuiMCP::Button("Torches ON in this cell")) {
				SetOverride(&Settings::forceCells, &Settings::forbidCells, snap.cellSpec, "This cell is now TORCH ON");
			}
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button("Torches OFF in this cell")) {
				SetOverride(&Settings::forbidCells, &Settings::forceCells, snap.cellSpec, "This cell is now TORCH OFF");
			}
			ImGuiMCP::EndDisabled();

			ImGuiMCP::BeginDisabled(!hasLoc);
			if (ImGuiMCP::Button("Torches ON in this whole location")) {
				SetOverride(&Settings::forceLocations, &Settings::forbidLocations, snap.locationSpec, "This location is now TORCH ON");
			}
			ImGuiMCP::SameLine();
			if (ImGuiMCP::Button("Torches OFF in this whole location")) {
				SetOverride(&Settings::forbidLocations, &Settings::forceLocations, snap.locationSpec, "This location is now TORCH OFF");
			}
			ImGuiMCP::EndDisabled();
			Tip("A location covers every cell that belongs to it, so one click can fix a whole stronghold or dungeon.");

			ImGuiMCP::BeginDisabled(!hasCell && !hasLoc);
			if (ImGuiMCP::Button("Remove my pins here")) {
				ClearOverrides(snap);
			}
			ImGuiMCP::EndDisabled();

			ImGuiMCP::SeparatorText("Followers");
			if (ImGuiMCP::Button("Fix stuck torches")) {
				Torch::RequestFix();
				g_status = "Close the menu: followers are fixed within a few seconds.";
			}
			Tip("For a follower who still visibly carries a torch although none is equipped. This normally happens automatically; the button forces it.");
			if (snap.followers.empty()) {
				ImGuiMCP::TextDisabled("No followers detected nearby.");
			} else {
				const int flags = ImGuiMCP::ImGuiTableFlags_RowBg | ImGuiMCP::ImGuiTableFlags_Borders | ImGuiMCP::ImGuiTableFlags_SizingStretchProp;
				if (ImGuiMCP::BeginTable("##followers", 5, flags)) {
					ImGuiMCP::TableSetupColumn("Name");
					ImGuiMCP::TableSetupColumn("Decision");
					ImGuiMCP::TableSetupColumn("Torch");
					ImGuiMCP::TableSetupColumn("Rule for this follower");
					ImGuiMCP::TableSetupColumn("Note");
					ImGuiMCP::TableHeadersRow();
					for (const auto& f : snap.followers) {
						ImGuiMCP::PushID(static_cast<int>(f.id));
						ImGuiMCP::TableNextRow();
						ImGuiMCP::TableNextColumn();
						ImGuiMCP::Text("%s", f.name.c_str());
						ImGuiMCP::TableNextColumn();
						ImGuiMCP::TextColored(VerdictColor(f.verdict), "%s", VerdictText(f.verdict));
						ImGuiMCP::TableNextColumn();
						ImGuiMCP::Text("%s", f.holdingTorch ? "in hand" : (f.visualOnly ? "visual only!" : "-"));
						ImGuiMCP::TableNextColumn();
						ImGuiMCP::BeginDisabled(f.baseSpec.empty());
						int mode = static_cast<int>(f.mode);
						ImGuiMCP::SetNextItemWidth(150.0f);
						if (ImGuiMCP::Combo("##rule", &mode, "Automatic\0Never use torch\0Hands off\0")) {
							SetFollowerMode(f.baseSpec, static_cast<Torch::Mode>(mode), f.name);
						}
						ImGuiMCP::EndDisabled();
						Tip(f.baseSpec.empty() ? "This follower is a generated actor and cannot be saved as a rule."
											   : "Automatic: follows the zone rules.\nNever use torch: this follower never holds a torch.\nHands off: the plugin never touches this follower's equipment at all (use it for a follower that misbehaves).");
						ImGuiMCP::TableNextColumn();
						ImGuiMCP::TextDisabled("%s", f.note.c_str());
						ImGuiMCP::PopID();
					}
					ImGuiMCP::EndTable();
				}
			}

			if (!snap.rules.empty()) {
				ImGuiMCP::SeparatorText("Saved follower rules");
				for (std::size_t i = 0; i < snap.rules.size(); ++i) {
					const auto& r = snap.rules[i];
					ImGuiMCP::PushID(static_cast<int>(i));
					ImGuiMCP::Text("%s: %s", r.name.c_str(), ModeText(r.mode));
					ImGuiMCP::SameLine();
					if (ImGuiMCP::SmallButton("Remove")) SetFollowerMode(r.spec, Torch::Mode::Automatic, r.name);
					ImGuiMCP::PopID();
				}
			}
		}

		void __stdcall RenderSettings()
		{
			DrawToolbar();
			auto& d = g_draft;

			ImGuiMCP::SeparatorText("General");
			CheckboxTip("Enabled", &d.enabled, "Master switch. When off, the plugin does nothing and the game behaves as vanilla.");

			ImGuiMCP::SeparatorText("Torches");
			SliderIntTip("Max followers with a torch", &d.maxTorchFollowers, 0, 6,
				"How many followers may hold a torch at the same time. The ones closest to you get it. 0 = no limit.");
			CheckboxTip("Allow torches in combat", &d.allowTorchInCombat,
				"Followers with a one-handed weapon or magic may keep or take a torch in combat (only if their left hand is free). Followers with a two-handed weapon or a bow never do.");
			CheckboxTip("Swap shield/spell for a torch when not fighting", &d.forceOverOffhand,
				"Out of combat, a follower may put away a shield or spell to hold a torch. In combat the left hand is never taken away from them.");
			CheckboxTip("Give a torch to followers who have none", &d.giveTorchIfMissing,
				"Adds one torch to their inventory when they need one. Off by default: the plugin does not touch inventories.");
			SliderFloatTip("Wait after loading / teleport (seconds)", &d.settleSeconds, 1.0f, 15.0f, "%.0f",
				"After a loading screen, a new cell or a teleport, followers' equipment is left alone for this long, because the game is still building them. Raise it if a follower ever crashes the game on arrival.");

			ImGuiMCP::SeparatorText("Hotkey: all follower torches off");
			CheckboxTip("Enable hotkey", &d.hotkeyEnabled, "Pressing the hotkey switches between 'all follower torches off' and automatic.");
			ImGuiMCP::Text("Current hotkey: %s", HotkeyText(d).c_str());
			if (g_capture == Capture::None) {
				if (ImGuiMCP::Button("Press a key combination...")) StartCapture(Capture::Combo);
				Tip("Click, then press the hotkey, for example hold Ctrl and press F7. A held Ctrl/Alt/Shift becomes the modifier automatically.");
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button("Set modifier by pressing a key")) StartCapture(Capture::Modifier);
				Tip("Choose ANY key as the modifier: it has to be held while you press the hotkey.");
				ImGuiMCP::SameLine();
				if (ImGuiMCP::Button("Clear hotkey")) {
					d.hotkeyKey = 0;
					d.hotkeyModifier = 0;
					g_dirty = true;
				}
			}
			PollCapture();
			KeyCombo("Key", &d.hotkeyKey, true, true, "The main key of the hotkey.");
			KeyCombo("Modifier (held together)", &d.hotkeyModifier, true, false, "Optional: this key must be held while pressing the main key. Any key works.");

			ImGuiMCP::SeparatorText("Outdoors");
			CheckboxTip("No torches in daylight", &d.forbidInDaylight, "Followers put torches away during the day. If off, daytime is left to vanilla behavior.");
			CheckboxTip("No torches in well-lit towns at night", &d.litAreaSuppress, "At night, areas full of street lights and lanterns do not need torches.");
			SliderFloatTip("Night starts later (hours)", &d.duskShiftHours, -4.0f, 4.0f, "%.1f", "Negative = torches come out earlier in the evening.");
			SliderFloatTip("Night ends later (hours)", &d.dawnShiftHours, -4.0f, 4.0f, "%.1f", "Positive = torches stay out longer in the morning.");

			ImGuiMCP::SeparatorText("Indoors");
			ImGuiMCP::TextWrapped("Homes, shops, temples, barracks and the like are detected from their names and types, and so are mines, caves, ruins and dungeons. The settings below only matter for places that cannot be recognized that way.");
			SliderIntTip("Lights that make a room 'bright'", &d.litLightCount, 5, 100, "A room with at least this many lights counts as well lit: no torches.");
			SliderFloatTip("Ambient level that makes a room 'bright'", &d.litAmbient, 20.0f, 200.0f, "%.0f", "A room at least this bright counts as well lit: no torches. The Status page shows the current values.");

			int undecided = 0;
			if (d.undecided == "Force" || d.undecided == "force") undecided = 1;
			else if (d.undecided == "Forbid" || d.undecided == "forbid") undecided = 2;
			if (ImGuiMCP::Combo("Unclear rooms", &undecided, "Vanilla behavior\0Torches on\0Torches off\0")) {
				d.undecided = undecided == 1 ? "Force" : (undecided == 2 ? "Forbid" : "Neutral");
				g_dirty = true;
			}
			Tip("What to do in a room that is neither clearly dark nor clearly bright.");

			ImGuiMCP::SeparatorText("Troubleshooting");
			CheckboxTip("Show the decision on screen", &d.debugNotify, "Shows a short message whenever the decision for your current cell changes.");
			CheckboxTip("Detailed log", &d.debugLog, "Writes every decision to SKSE/AdaptiveFollowerTorch.log.");

			ImGuiMCP::Spacing();
			ImGuiMCP::TextDisabled("More options (word lists, location types, follower detection, manual overrides) are in AdaptiveFollowerTorch.ini.");
		}
	}

	void Register()
	{
		static bool done = false;
		if (done) {
			return;
		}
		// The framework DLL must already be loaded: SKSE loads plugins alphabetically, so we must
		// not register from SKSEPluginLoad (SKSEMenuFramework.dll loads after AdaptiveFollowerTorch.dll).
		if (!SKSEMenuFramework::IsInstalled() || !GetMenuFrameworkModule()) {
			logger::info("SKSE Menu Framework not found; the in-game menu is disabled (the INI still works).");
			return;
		}
		done = true;

		SKSEMenuFramework::SetSection(kSection);
		SKSEMenuFramework::AddSectionItem("Status", RenderStatus);
		SKSEMenuFramework::AddSectionItem("Settings", RenderSettings);
		logger::info("SKSE Menu Framework {} detected; menu pages registered.", SKSEMenuFramework::GetMenuFrameworkVersion());
	}
}
