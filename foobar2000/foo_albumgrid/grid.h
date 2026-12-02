#pragma once

#define ALBUMGRID_VERSION "1.2.1"

// Default title formatting patterns (overridable in Advanced Preferences).
//
// The grouping pattern decides what counts as one tile. It is deliberately the
// album title alone: every track tagged with the same album title lands in one
// tile, no matter how inconsistent the album artist, date or disc tags are.
// Tracks that carry no %album% fall back to %title%, which is what makes stray
// singles show up as one tile each instead of a single nameless blob.
//
// The key is compared case-insensitively with whitespace collapsed, so
// "Abbey Road", "abbey road" and "Abbey  Road " are all the same tile.
#define DEFAULT_PATTERN_GROUP  "$if2(%album%,%title%)"
#define DEFAULT_PATTERN_TITLE  "$if2(%album%,%title%)"
#define DEFAULT_PATTERN_ARTIST "$if2(%album artist%,%artist%)"
#define DEFAULT_PATTERN_DATE   "$left(%date%,4)"
#define DEFAULT_PLAYLIST_NAME  "Album Grid"

namespace albumgrid {

	// -----------------------------------------------------------------
	// Configuration, stored per UI element instance.
	// -----------------------------------------------------------------

	enum sort_mode_t {
		sort_artist = 0,
		sort_album,
		sort_date_desc,
		sort_date_asc,
		sort_added_desc,
		sort_added_asc,
		sort_track_count,
		sort_random,
		sort_mode_total
	};

	const char* sortModeName(uint32_t mode);
	const char* sortModeShortName(uint32_t mode);

	struct config_t {
		uint32_t thumbSize = 140;
		uint32_t sortMode = sort_artist;
		bool showTitle = true;
		bool showArtist = true;
		bool showDate = true;
		bool showHeader = true;      // the filter / sort bar
		bool sortReverse = false;
		bool showDrawer = true;      // the details drawer at the bottom
		uint32_t drawerHeight = 190; // logical pixels at 96 dpi

		void sanitize();
	};

	struct patterns_t {
		pfc::string8 group = DEFAULT_PATTERN_GROUP;
		pfc::string8 title = DEFAULT_PATTERN_TITLE;
		pfc::string8 artist = DEFAULT_PATTERN_ARTIST;
		pfc::string8 date = DEFAULT_PATTERN_DATE;
	};

	patterns_t readPatterns();
	pfc::string8 readTargetPlaylistName();

	// -----------------------------------------------------------------
	// A move-only owner for one GDI bitmap.
	// -----------------------------------------------------------------

	struct gdi_bitmap {
		HBITMAP handle = nullptr;
		int width = 0, height = 0;

		gdi_bitmap() = default;
		~gdi_bitmap() { reset(); }

		gdi_bitmap(const gdi_bitmap&) = delete;
		gdi_bitmap& operator=(const gdi_bitmap&) = delete;

		gdi_bitmap(gdi_bitmap&& other) noexcept
			: handle(other.handle), width(other.width), height(other.height) {
			other.handle = nullptr; other.width = other.height = 0;
		}
		gdi_bitmap& operator=(gdi_bitmap&& other) noexcept {
			if (this != &other) {
				reset();
				handle = other.handle; width = other.width; height = other.height;
				other.handle = nullptr; other.width = other.height = 0;
			}
			return *this;
		}

		bool valid() const { return handle != nullptr; }
		void reset() {
			if (handle != nullptr) { DeleteObject(handle); handle = nullptr; }
			width = height = 0;
		}
		void assign(HBITMAP h, int w, int ht) {
			reset();
			handle = h; width = w; height = ht;
		}
	};

	// -----------------------------------------------------------------
	// One tile.
	// -----------------------------------------------------------------

	struct album_t {
		pfc::string8 title, artist, date, genre;
		double lengthSeconds = 0;        // summed track lengths, for the drawer
		pfc::string8 sortKey1, sortKey2;
		pfc::string8 searchKey;          // lowercase title, for type-to-find
		pfc::string8 filterKey;          // lowercase title + artist + date
		std::wstring wTitle, wArtist, wDate;   // pre-widened, so painting allocates nothing
		metadb_handle_list tracks;

		// Artwork state - filled in lazily while painting.
		fb2k::imageRef image;
		fb2k::objRef loadOp;             // in-flight load, held so it is not cancelled
		gdi_bitmap thumb;                // the cover, pre-scaled to the drawn size
		uint32_t thumbBox = 0;           // art box the thumbnail was scaled for
		bool artRequested = false;
		bool artMissing = false;
		uint32_t artSize = 0;            // size the cached image was requested at

		// Position in the filtered view, or SIZE_MAX when filtered out.
		size_t viewPos = SIZE_MAX;
	};

	typedef std::shared_ptr<std::vector<album_t>> albums_ptr;

	// Precompiled title formatting scripts. Compiled on the main thread, used
	// from a worker thread afterwards.
	struct scripts_t {
		titleformat_object::ptr group, title, artist, date, genre, sort1, sort2, trackOrder;
		int dir1 = 1;
		bool random = false;
		bool byTrackCount = false;
		bool byDateAdded = false;
		bool reverse = false;
	};

	scripts_t compileScripts(const patterns_t& patterns, const config_t& config);

	// Builds the album list off the main thread. Calls `done` on the main thread.
	void buildAlbums(metadb_handle_list_cref tracks, const scripts_t& scripts,
		std::function<void(albums_ptr)> done);

	void sortAlbums(std::vector<album_t>& albums, const scripts_t& scripts);

	// -----------------------------------------------------------------
	// The grid window. Plain Win32; deletes itself on WM_NCDESTROY.
	// -----------------------------------------------------------------

	class elem_instance;

	//! Owns a library / metadb callback registration with a virtual destructor,
	//! so the window can hold it without knowing the concrete type.
	struct callback_holder {
		virtual ~callback_holder() {}
	};

	class grid_window {
	public:
		static grid_window* create(HWND parent, elem_instance* owner,
			ui_element_instance_callback::ptr callback, const config_t& cfg);

		HWND hwnd() const { return m_hwnd; }
		void destroy();

		const config_t& config() const { return m_config; }
		void onColorsChanged();
		void onFontChanged();
		void detachOwner() { m_owner = nullptr; }

		//! Schedules a rebuild of the album list. Safe to call from the main thread only.
		void requestRefresh(bool immediate);

	private:
		grid_window(elem_instance* owner, ui_element_instance_callback::ptr callback, const config_t& cfg);
		~grid_window();

		static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
		static LRESULT CALLBACK editProc(HWND, UINT, WPARAM, LPARAM);
		LRESULT handleMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled);

		// layout / scrolling
		struct layout_t {
			int cellW = 1, cellH = 1;
			int columns = 1;
			int rows = 0;
			int originX = 0;
			int artSize = 1;
			int textH = 0;
			int totalH = 0;
			int clientW = 0, clientH = 0;
			int sbW = 17;                // width reserved for the scrollbars
			int gridTop = 0;             // first pixel row below the header
			int gridRight = 0;           // clientW minus the scrollbar column
			int splitTop = 0;            // top of the drawer splitter
			int drawerTop = 0;           // first pixel row of the drawer body
			int gridH = 0;               // viewport height of the grid itself
			bool haveDrawer = false;
		};

		//! One row of the drawer's track list, pre-formatted.
		struct track_row_t {
			std::wstring num, title, dur;
		};

		// the filtered view
		size_t viewCount() const { return m_view.size(); }
		album_t& at(size_t viewIndex) { return m_albums[m_view[viewIndex]]; }
		const album_t& at(size_t viewIndex) const { return m_albums[m_view[viewIndex]]; }
		void rebuildView(bool keepSelection);
		void applyFilterFromEdit();

		// painting
		void onPaint();
		void drawCell(HDC dc, const layout_t& lo, size_t viewIndex, const RECT& rcCell, bool windowFocused);
		void drawPlaceholder(HDC dc, const RECT& rcArt);
		void drawStatusText(HDC dc, const RECT& rcClient, const layout_t& lo);
		void drawHeader(HDC dc, const layout_t& lo);
		void drawDrawer(HDC dc, const layout_t& lo);
		void ensureThumb(album_t& a, int artSize);
		bool renderCover(fb2k::imageRef image, int box, gdi_bitmap& out);
		void releaseBackBuffer();
		void ensureBackBuffer(int cx, int cy);
		void ensureFonts();
		void releaseFonts();
		void refreshColors();
		void releaseBrushes();
		void invalidateCell(size_t viewIndex);
		void invalidateDrawer();

		// the details drawer
		int drawerRowHeight() const;
		RECT drawerCoverRect(const layout_t& lo) const;
		RECT drawerInfoRect(const layout_t& lo) const;
		RECT drawerListRect(const layout_t& lo) const;
		void updateDrawer();
		void resetDrawer();
		void updateDrawerScrollBar();
		void setDrawerScroll(int pos);
		size_t drawerHitTest(const layout_t& lo, POINT pt) const;
		void ensureTrackScripts();
		void requestDrawerCover();
		void onDrawerCoverLoaded(uint64_t generation, fb2k::objRef obj);
		void ensureDrawerCover(int box);
		void playDrawerTrack(size_t row);
		void showTrackContextMenu(POINT ptScreen, metadb_handle_list_cref tracks);

		// header controls
		int headerHeight() const;
		void headerLayout(const layout_t& lo, RECT& rcLabel, RECT& rcEdit, RECT& rcSort, RECT& rcCount) const;
		void ensureHeaderControls();
		void layoutHeaderControls();
		void ensureScrollBars();
		void layoutScrollBars();
		void showSortMenu();

		layout_t computeLayout() const;
		RECT cellRect(const layout_t& lo, size_t viewIndex) const;
		void visibleRange(const layout_t& lo, size_t& first, size_t& last) const;
		void updateScrollBar();
		void setScrollPos(int pos, bool redraw = true);
		void scrollBy(int delta);
		size_t hitTest(POINT pt) const;
		void ensureVisible(size_t viewIndex);
		void refreshHoverFromCursor();

		// data
		void doRefresh();
		void applyAlbums(albums_ptr albums, uint64_t generation);
		void requestArt(const layout_t& lo, size_t first, size_t last);
		void requestVisibleArt();
		void onArtLoaded(size_t index, uint64_t generation, uint32_t size, fb2k::objRef obj);
		void dropArtwork();
		void dropThumbs();
		void noteArtLive(size_t index, int artSize);
		void trimArtCache(size_t firstVisible, size_t lastVisible);

		// interaction
		void onLButtonDown(POINT pt, UINT flags);
		void onRButtonUp(POINT pt);
		void onKeyDown(UINT key);
		void onChar(wchar_t ch);
		void moveFocus(int delta, bool shift, bool ctrl);
		void select(size_t viewIndex, bool shift, bool ctrl);
		void selectAll();
		metadb_handle_list selectedTracks() const;
		void playSelection();
		void showContextMenu(POINT ptScreen);
		void setConfigAndRelayout(const config_t& cfg, bool reloadArt);
		void pushConfigToOwner();
		void typeToFind(const wchar_t* text);

		// state
		HWND m_hwnd = nullptr;
		HWND m_edit = nullptr;
		HWND m_sbGrid = nullptr;       // scrollbar over the grid region only
		HWND m_sbTracks = nullptr;     // scrollbar over the drawer's track list
		WNDPROC m_editProcOld = nullptr;
		elem_instance* m_owner = nullptr;
		ui_element_instance_callback::ptr m_callback;
		config_t m_config;
		patterns_t m_patterns;

		std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
		std::vector<album_t> m_albums;
		std::vector<size_t> m_view;
		pfc::string8 m_filter;            // lowercase needle, empty = show everything
		uint64_t m_generation = 0;        // album list identity
		uint64_t m_artGeneration = 0;     // artwork identity (bumped when thumbnails are dropped)
		bool m_loading = false;
		bool m_libraryWaiting = false;
		bool m_bufferDirty = true;        // back buffer contents cannot be trusted
		bool m_scrollBusy = false;        // mid-fling: take cache hits only
		bool m_sortHot = false;           // mouse over the sort button
		bool m_dragSplitter = false;
		int m_dragStartY = 0;
		int m_dragStartHeight = 0;
		int m_dpi = 96;
		int m_sbW = 17;

		// Details drawer
		size_t m_drawerFor = SIZE_MAX;    // real album index the drawer shows
		uint64_t m_drawerGeneration = 0;
		std::wstring m_drawerTitleW;
		std::vector<std::wstring> m_drawerInfoW;
		std::vector<track_row_t> m_drawerRows;
		int m_drawerScroll = 0;
		size_t m_drawerSel = SIZE_MAX;
		size_t m_drawerHover = SIZE_MAX;
		fb2k::imageRef m_drawerImage;     // cover at drawer resolution
		fb2k::objRef m_drawerImageOp;
		gdi_bitmap m_drawerCover;
		int m_drawerCoverBox = 0;
		titleformat_object::ptr m_tfTrackNum, m_tfTrackTitle;

		// Simple FIFO cap on retained thumbnails; the core keeps its own cache,
		// so dropping ours only costs a cheap re-fetch.
		std::vector<size_t> m_artOrder;
		size_t m_artBudget = 256;

		int m_scrollPos = 0;
		size_t m_focus = SIZE_MAX;
		size_t m_anchor = SIZE_MAX;
		size_t m_hover = SIZE_MAX;
		std::vector<bool> m_selected;

		HDC m_memDC = nullptr;
		HBITMAP m_memBmp = nullptr;
		HBITMAP m_memBmpOld = nullptr;
		int m_memCX = 0, m_memCY = 0;
		HDC m_thumbDC = nullptr;          // scratch DC for blitting cached thumbnails

		HFONT m_fontBold = nullptr;
		HFONT m_fontNormal = nullptr;
		HFONT m_fontGlyph = nullptr;
		int m_lineH = 16;
		int m_glyphSize = 0;

		COLORREF m_clrText = 0;
		COLORREF m_clrBack = 0xFFFFFF;
		COLORREF m_clrDim = 0x808080;
		COLORREF m_clrAccent = 0xC06000;

		// Brushes used every paint, created once per color change.
		HBRUSH m_brBack = nullptr;
		HBRUSH m_brField = nullptr;
		HBRUSH m_brHeader = nullptr;
		HBRUSH m_brLine = nullptr;
		HBRUSH m_brPlaceholder = nullptr;
		HBRUSH m_brPlaceholderEdge = nullptr;
		HBRUSH m_brSel = nullptr;
		HBRUSH m_brSelHot = nullptr;
		HBRUSH m_brHot = nullptr;
		HBRUSH m_brSelEdge = nullptr;
		HBRUSH m_brFocusEdge = nullptr;
		HBRUSH m_brSortHot = nullptr;

		std::wstring m_findText;
		DWORD m_findTick = 0;

		std::unique_ptr<callback_holder> m_libCallback;
		std::unique_ptr<callback_holder> m_tagCallback;
	};

	// -----------------------------------------------------------------
	// The UI element service instance.
	// -----------------------------------------------------------------

	extern const GUID guid_element;

	class elem_instance : public ui_element_instance {
	public:
		elem_instance(ui_element_config::ptr cfg, ui_element_instance_callback::ptr callback);
		~elem_instance();

		void initializeWindow(HWND parent);

		fb2k::hwnd_t get_wnd() override;
		void set_configuration(ui_element_config::ptr data) override;
		ui_element_config::ptr get_configuration() override;
		GUID get_guid() override { return guid_element; }
		GUID get_subclass() override { return ui_element_subclass_media_library_viewers; }
		void notify(const GUID& what, t_size param1, const void* param2, t_size param2size) override;
		void set_default_focus() override;

		// Called by the window.
		void onConfigChanged(const config_t& cfg) { m_config = cfg; }
		void onWindowDestroyed() { m_window = nullptr; }

	private:
		config_t m_config;
		ui_element_instance_callback::ptr m_callback;
		grid_window* m_window = nullptr;
	};

	config_t parseConfig(ui_element_config::ptr cfg);
	ui_element_config::ptr buildConfig(const config_t& cfg);

} // namespace albumgrid
