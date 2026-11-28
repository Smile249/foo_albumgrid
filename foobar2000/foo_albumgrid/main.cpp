#include "stdafx.h"
#include "grid.h"

DECLARE_COMPONENT_VERSION(
	"Album Grid",
	ALBUMGRID_VERSION,
	"Album Grid " ALBUMGRID_VERSION "\n"
	"A Media Library viewer that shows every album and single in your library as a\n"
	"grid of covers with title, artist and date.\n"
	"\n"
	"Add it through Preferences > Display > Default User Interface > Layout,\n"
	"or open it as a window from Library > Album Grid.\n"
	"\n"
	"Right-click the grid for playback commands and view options.\n"
	"Title formatting patterns live in Preferences > Advanced > Display > Album Grid."
);

VALIDATE_COMPONENT_FILENAME("foo_albumgrid.dll");

namespace albumgrid {

	// ---------------------------------------------------------------------
	// Advanced preferences: title formatting patterns.
	// Using Advanced Preferences avoids shipping a dialog resource, which in
	// turn keeps this component free of ATL/WTL.
	// ---------------------------------------------------------------------

	static constexpr GUID guid_branch = { 0x6e1b2a44, 0x3c9d, 0x4f1e, { 0x9a, 0x2b, 0x51, 0x08, 0xd7, 0x34, 0x6b, 0x11 } };
	// Re-keyed when the default grouping pattern changed to the album title
	// alone. An advconfig entry keeps whatever was stored under its GUID, so
	// profiles that already ran the old build would otherwise be stuck with the
	// old artist|album|date pattern and keep splitting albums apart.
	static constexpr GUID guid_pattern_group = { 0x9a4e3b71, 0x6c28, 0x4f90, { 0x8d, 0x15, 0xb3, 0x7a, 0x0e, 0x62, 0x51, 0x44 } };
	static constexpr GUID guid_pattern_title = { 0x2a93c6e7, 0x0f31, 0x4b58, { 0x85, 0xd4, 0x6a, 0x90, 0x3f, 0x11, 0xcd, 0x02 } };
	static constexpr GUID guid_pattern_artist = { 0x3bc45d18, 0x72a0, 0x4e27, { 0x91, 0x66, 0x2d, 0x5b, 0xe8, 0x74, 0x19, 0x03 } };
	static constexpr GUID guid_pattern_date = { 0x4ce56f29, 0xa5b1, 0x4c39, { 0xaf, 0x78, 0x3e, 0x6c, 0xf9, 0x85, 0x2a, 0x04 } };
	static constexpr GUID guid_playlist_name = { 0x5df67a3a, 0xb6c2, 0x4d4a, { 0xbe, 0x89, 0x4f, 0x7d, 0x0a, 0x96, 0x3b, 0x05 } };

	enum {
		order_group,
		order_title,
		order_artist,
		order_date,
		order_playlist
	};

	static advconfig_branch_factory g_branch(
		"Album Grid", guid_branch, advconfig_entry::guid_branch_display, 0);

	static advconfig_string_factory g_patternGroup(
		"Album grouping pattern", guid_pattern_group, guid_branch, order_group,
		DEFAULT_PATTERN_GROUP);

	static advconfig_string_factory g_patternTitle(
		"Tile line 1 (title)", guid_pattern_title, guid_branch, order_title,
		DEFAULT_PATTERN_TITLE);

	static advconfig_string_factory g_patternArtist(
		"Tile line 2 (artist)", guid_pattern_artist, guid_branch, order_artist,
		DEFAULT_PATTERN_ARTIST);

	static advconfig_string_factory g_patternDate(
		"Tile line 3 (date)", guid_pattern_date, guid_branch, order_date,
		DEFAULT_PATTERN_DATE);

	static advconfig_string_factory g_playlistName(
		"Target playlist for \"Play\"", guid_playlist_name, guid_branch, order_playlist,
		DEFAULT_PLAYLIST_NAME);

	patterns_t readPatterns() {
		patterns_t p;
		pfc::string8 tmp;
		g_patternGroup.get(tmp); p.group = tmp.c_str();
		g_patternTitle.get(tmp); p.title = tmp.c_str();
		g_patternArtist.get(tmp); p.artist = tmp.c_str();
		g_patternDate.get(tmp); p.date = tmp.c_str();

		if (p.group.is_empty()) p.group = DEFAULT_PATTERN_GROUP;
		return p;
	}

	pfc::string8 readTargetPlaylistName() {
		pfc::string8 name;
		g_playlistName.get(name);
		if (name.is_empty()) name = DEFAULT_PLAYLIST_NAME;
		return name;
	}

	// ---------------------------------------------------------------------
	// GDI+ lifetime. The core keeps GDI+ loaded because fb2k::image hands out
	// Gdiplus::Image objects, but we take our own token so we never depend on
	// that implementation detail.
	// ---------------------------------------------------------------------

	namespace {
		class initquit_gdiplus : public initquit {
		public:
			void on_init() override {
				Gdiplus::GdiplusStartupInput input;
				Gdiplus::GdiplusStartup(&m_token, &input, nullptr);
			}
			void on_quit() override {
				if (m_token != 0) {
					Gdiplus::GdiplusShutdown(m_token);
					m_token = 0;
				}
			}
		private:
			ULONG_PTR m_token = 0;
		};

		static initquit_factory_t<initquit_gdiplus> g_initquit_gdiplus;
	}

} // namespace albumgrid
