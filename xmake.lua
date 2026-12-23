-- AdaptiveFollowerTorch: build script (requires xmake >= 3.0.0)
set_xmakever("3.0.0")
set_project("AdaptiveFollowerTorch")
set_version("1.1.0")
set_license("GPL-3.0")            -- CommonLibSSE-NG is GPL-3.0-or-later (see the License section of the tutorial)
set_arch("x64")
set_languages("c++23")
set_warnings("allextra")
set_encodings("utf-8")

add_rules("mode.debug", "mode.releasedbg")
add_rules("plugin.vsxmake.autoupdate")
set_defaultmode("releasedbg")

-- Runtimes compiled into ONE dll:
--   skyrim_se = 1.5.97
--   skyrim_ae = 1.6.x (including 1.6.1170 and the GOG build 1.6.1179) and 1.7.x (1.7.104)
--   skyrim_vr = not used
-- Must be called BEFORE includes().
set_config("skyrim_se", true)
set_config("skyrim_ae", true)
set_config("skyrim_vr", false)

includes("lib/commonlibsse-ng")   -- git submodule (see the tutorial)

target("AdaptiveFollowerTorch", function()
    add_deps("commonlibsse-ng")

    -- This rule generates the SKSEPluginInfo(...) declaration for us:
    --   RuntimeCompatibility = AddressLibrary  (SE/AE/1.7 through Address Library)
    --   StructCompatibility  = Independent     (no dependency on per-version struct layouts)
    --   -> sets AddressLibraryV5 + NoStructUse + AddressLibraryPostAE, which SKSE 2.3.x needs for Skyrim 1.7.x
    add_rules("commonlibsse-ng.plugin", {
        name = "AdaptiveFollowerTorch",
        author = "YourName",
        contact = "",
        description = "Adaptively decides when followers and companions use torches."
    })

    set_pcxxheader("src/PCH.h")

    -- lib/skse-mcp is the header-only SKSE Menu Framework SDK (MIT), added as a git submodule.
    add_includedirs("src", "lib/skse-mcp/include")

    -- <windows.h> is pulled in by the Menu Framework SDK header; keep it from defining min/max macros.
    add_defines("NOMINMAX", "WIN32_LEAN_AND_MEAN")

    add_files("src/*.cpp")
    add_headerfiles("src/*.h")
end)
