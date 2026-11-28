#include "stdafx.h"
#include "grid.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "msimg32.lib")

namespace albumgrid {

	namespace {

		const wchar_t k_className[] = L"{8F3A7C21-5D64-4B0E-9A17-3C2E1F6B84D9}";

		enum {
			TIMER_REFRESH = 1,
			TIMER_FIND = 2,
			TIMER_FILTER = 3,
			TIMER_ART = 4,
			TIMER_DRAWER = 5
		};

		enum {
			IDC_PLAY = 1,
			IDC_REFRESH,
			IDC_SHOW_TITLE,
			IDC_SHOW_ARTIST,
			IDC_SHOW_DATE,
			IDC_SHOW_HEADER,
			IDC_SHOW_DRAWER,
			IDC_SORT_REVERSE,
			IDC_CLEAR_FILTER,
			IDC_EDIT_FILTER,
			IDC_SB_GRID,
			IDC_SB_TRACKS,
			IDC_SIZE_BASE = 16,     // + preset index
			IDC_SORT_BASE = 48,     // + sort mode
			IDC_CM_BASE = 1024,
			IDC_CM_COUNT = 50000
		};

		const uint32_t k_sizePresets[] = { 80, 110, 140, 180, 240, 320 };
		const char* const k_sizeNames[] = { "Tiny", "Small", "Medium", "Large", "Very large", "Huge" };
		const size_t k_sizePresetCount = _countof(k_sizePresets);

		struct create_param_t {
			grid_window* obj = nullptr;
			bool ncCreateSeen = false;
		};

		const int k_padX = 8;
		const int k_padY = 8;
		const int k_marginY = 6;
		const int k_textGap = 5;

		// Details drawer geometry, in logical pixels at 96 dpi.
		const int k_splitH = 5;
		const int k_drawerPad = 10;
		const int k_drawerCoverMax = 150;
		const int k_drawerInfoW = 220;
		const int k_trackNumW = 30;
		const int k_trackDurW = 52;
		const int k_trackGap = 8;

		pfc::string8 formatDuration(double seconds) {
			pfc::string8 out;
			if (seconds <= 0) return out;
			uint64_t t = (uint64_t)(seconds + 0.5);
			const uint64_t h = t / 3600; t %= 3600;
			const uint64_t m = t / 60;
			const uint64_t s = t % 60;
			char buf[64];
			if (h > 0) sprintf_s(buf, "%llu:%02llu:%02llu", h, m, s);
			else sprintf_s(buf, "%llu:%02llu", m, s);
			out = buf;
			return out;
		}

		COLORREF blend(COLORREF a, COLORREF b, int percentA) {
			const int p = percentA, q = 100 - percentA;
			return RGB(
				(GetRValue(a) * p + GetRValue(b) * q) / 100,
				(GetGValue(a) * p + GetGValue(b) * q) / 100,
				(GetBValue(a) * p + GetBValue(b) * q) / 100);
		}

		std::wstring widen(const char* utf8) {
			if (utf8 == nullptr || *utf8 == 0) return std::wstring();
			pfc::stringcvt::string_wide_from_utf8 tmp(utf8);
			return std::wstring(tmp.get_ptr(), tmp.length());
		}

		int dpiOf(HWND wnd) {
			// GetDpiForWindow is Windows 10 1607+; fall back for anything older.
			typedef UINT(WINAPI* pfnGetDpiForWindow)(HWND);
			static pfnGetDpiForWindow fn = []() -> pfnGetDpiForWindow {
				HMODULE mod = GetModuleHandleW(L"user32.dll");
				return mod ? (pfnGetDpiForWindow)GetProcAddress(mod, "GetDpiForWindow") : nullptr;
			}();
			if (fn != nullptr) {
				const UINT dpi = fn(wnd);
				if (dpi >= 72) return (int)dpi;
			}
			HDC dc = GetDC(wnd);
			int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
			if (dc) ReleaseDC(wnd, dc);
			return dpi >= 72 ? dpi : 96;
		}

		//! Library change notifications.
		class lib_callback : public callback_holder, public library_callback_dynamic_impl_base {
		public:
			lib_callback(grid_window* owner) : m_owner(owner) {}
			void on_items_added(metadb_handle_list_cref) override { m_owner->requestRefresh(false); }
			void on_items_removed(metadb_handle_list_cref) override { m_owner->requestRefresh(false); }
			void on_items_modified(metadb_handle_list_cref) override { m_owner->requestRefresh(false); }
		private:
			grid_window* const m_owner;
		};

		//! Tag change notifications.
		class tag_callback : public callback_holder, public metadb_io_callback_dynamic_impl_base {
		public:
			tag_callback(grid_window* owner) : m_owner(owner) {}
			void on_changed_sorted(metadb_handle_list_cref, bool) override { m_owner->requestRefresh(false); }
		private:
			grid_window* const m_owner;
		};

	} // namespace

	// =====================================================================
	// Construction / destruction
	// =====================================================================

	grid_window::grid_window(elem_instance* owner, ui_element_instance_callback::ptr callback, const config_t& cfg)
		: m_owner(owner), m_callback(callback), m_config(cfg) {
		m_config.sanitize();
		m_patterns = readPatterns();
	}

	grid_window::~grid_window() {
		*m_alive = false;
		m_albums.clear();              // frees cached thumbnails
		releaseFonts();
		releaseBackBuffer();
		if (m_thumbDC != nullptr) { DeleteDC(m_thumbDC); m_thumbDC = nullptr; }
		releaseBrushes();
	}

	grid_window* grid_window::create(HWND parent, elem_instance* owner,
		ui_element_instance_callback::ptr callback, const config_t& cfg) {

		static bool classRegistered = false;
		if (!classRegistered) {
			WNDCLASSEXW wc = {};
			wc.cbSize = sizeof(wc);
			wc.style = CS_DBLCLKS;
			wc.lpfnWndProc = &grid_window::wndProc;
			wc.hInstance = core_api::get_my_instance();
			wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
			wc.lpszClassName = k_className;
			if (RegisterClassExW(&wc) == 0) {
				if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
			}
			classRegistered = true;
		}

		// The window object deletes itself on WM_NCDESTROY, so creation failure
		// has to tell apart "never reached WM_NCCREATE" from "already gone".
		create_param_t param;
		param.obj = new grid_window(owner, callback, cfg);

		HWND wnd = CreateWindowExW(
			0, k_className, L"",
			// No WS_VSCROLL: the grid and the drawer each own a scrollbar
			// control, so each bar covers only its own region.
			WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPCHILDREN,
			0, 0, 0, 0, parent, nullptr, core_api::get_my_instance(), &param);
		if (wnd == nullptr) {
			if (!param.ncCreateSeen) delete param.obj;
			return nullptr;
		}

		return param.obj;
	}

	void grid_window::destroy() {
		if (m_hwnd != nullptr) DestroyWindow(m_hwnd);
	}

	// =====================================================================
	// Window procedure
	// =====================================================================

	LRESULT CALLBACK grid_window::wndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
		grid_window* self = reinterpret_cast<grid_window*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));

		if (msg == WM_NCCREATE) {
			CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
			create_param_t* param = reinterpret_cast<create_param_t*>(cs->lpCreateParams);
			param->ncCreateSeen = true;
			self = param->obj;
			self->m_hwnd = wnd;
			SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
			return DefWindowProcW(wnd, msg, wp, lp);
		}

		if (self == nullptr) return DefWindowProcW(wnd, msg, wp, lp);

		if (msg == WM_NCDESTROY) {
			SetWindowLongPtrW(wnd, GWLP_USERDATA, 0);
			self->m_hwnd = nullptr;
			if (self->m_owner != nullptr) self->m_owner->onWindowDestroyed();
			LRESULT r = DefWindowProcW(wnd, msg, wp, lp);
			delete self;
			return r;
		}

		bool handled = true;
		LRESULT result = 0;
		try {
			result = self->handleMessage(msg, wp, lp, handled);
		} catch (std::exception const& e) {
			handled = true;
			result = 0;
			FB2K_console_formatter() << "Album Grid: " << e.what();
		} catch (...) {
			handled = true;
			result = 0;
		}
		if (!handled) return DefWindowProcW(wnd, msg, wp, lp);
		return result;
	}

	//! Subclass of the filter edit box, so Escape / Enter / Tab go where the
	//! user expects instead of beeping.
	LRESULT CALLBACK grid_window::editProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
		grid_window* self = reinterpret_cast<grid_window*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
		WNDPROC old = (self != nullptr) ? self->m_editProcOld : nullptr;

		if (self != nullptr) {
			if (msg == WM_KEYDOWN) {
				if (wp == VK_ESCAPE) {
					if (GetWindowTextLengthW(wnd) > 0) SetWindowTextW(wnd, L"");
					else if (self->m_hwnd != nullptr) SetFocus(self->m_hwnd);
					return 0;
				}
				if (wp == VK_RETURN || wp == VK_TAB || wp == VK_DOWN) {
					if (self->m_hwnd != nullptr) SetFocus(self->m_hwnd);
					if (wp != VK_TAB && self->viewCount() > 0 && self->m_focus == SIZE_MAX) {
						self->select(0, false, false);
					}
					return 0;
				}
			} else if (msg == WM_CHAR && (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_TAB)) {
				return 0;   // swallow, otherwise the edit beeps
			}
		}

		if (old != nullptr) return CallWindowProcW(old, wnd, msg, wp, lp);
		return DefWindowProcW(wnd, msg, wp, lp);
	}

	LRESULT grid_window::handleMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) {
		switch (msg) {
		case WM_CREATE:
			m_dpi = dpiOf(m_hwnd);
			refreshColors();
			ensureFonts();
			if (m_callback.is_valid() && m_callback->is_dark_mode()) {
				SetWindowTheme(m_hwnd, L"DarkMode_Explorer", nullptr);
			}
			m_sbW = std::max(10, GetSystemMetrics(SM_CXVSCROLL));
			ensureHeaderControls();
			ensureScrollBars();
			layoutHeaderControls();
			layoutScrollBars();
			m_libCallback.reset(new lib_callback(this));
			m_tagCallback.reset(new tag_callback(this));
			requestRefresh(true);
			return 0;

		case WM_DESTROY:
			KillTimer(m_hwnd, TIMER_REFRESH);
			KillTimer(m_hwnd, TIMER_FIND);
			KillTimer(m_hwnd, TIMER_FILTER);
			KillTimer(m_hwnd, TIMER_ART);
			KillTimer(m_hwnd, TIMER_DRAWER);
			m_libCallback.reset();
			m_tagCallback.reset();
			if (m_edit != nullptr) {
				if (m_editProcOld != nullptr) {
					SetWindowLongPtrW(m_edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(m_editProcOld));
					m_editProcOld = nullptr;
				}
				SetWindowLongPtrW(m_edit, GWLP_USERDATA, 0);
				DestroyWindow(m_edit);
				m_edit = nullptr;
			}
			if (m_sbGrid != nullptr) { DestroyWindow(m_sbGrid); m_sbGrid = nullptr; }
			if (m_sbTracks != nullptr) { DestroyWindow(m_sbTracks); m_sbTracks = nullptr; }
			m_drawerImage.release();
			m_drawerImageOp.release();
			m_drawerCover.reset();
			dropArtwork();
			return 0;

		case WM_ERASEBKGND:
			return 1;

		case WM_PAINT:
			onPaint();
			return 0;

		case WM_SIZE:
			layoutHeaderControls();
			layoutScrollBars();
			m_bufferDirty = true;
			updateScrollBar();
			updateDrawerScrollBar();
			InvalidateRect(m_hwnd, nullptr, FALSE);
			return 0;

		case WM_COMMAND:
			if (m_edit != nullptr && reinterpret_cast<HWND>(lp) == m_edit && HIWORD(wp) == EN_CHANGE) {
				SetTimer(m_hwnd, TIMER_FILTER, 180, nullptr);
				return 0;
			}
			break;

		case WM_CTLCOLOREDIT:
		case WM_CTLCOLORSTATIC: {
			HDC edc = reinterpret_cast<HDC>(wp);
			SetTextColor(edc, m_clrText);
			SetBkColor(edc, blend(m_clrText, m_clrBack, 8));
			return reinterpret_cast<LRESULT>(m_brField);
		}

		case WM_TIMER:
			if (wp == TIMER_REFRESH) {
				KillTimer(m_hwnd, TIMER_REFRESH);
				doRefresh();
				return 0;
			}
			if (wp == TIMER_FIND) {
				KillTimer(m_hwnd, TIMER_FIND);
				m_findText.clear();
				return 0;
			}
			if (wp == TIMER_FILTER) {
				KillTimer(m_hwnd, TIMER_FILTER);
				applyFilterFromEdit();
				return 0;
			}
			if (wp == TIMER_ART) {
				KillTimer(m_hwnd, TIMER_ART);
				m_scrollBusy = false;
				requestVisibleArt();
				return 0;
			}
			if (wp == TIMER_DRAWER) {
				KillTimer(m_hwnd, TIMER_DRAWER);
				requestDrawerCover();
				return 0;
			}
			break;

		case WM_VSCROLL: {
			const int code = LOWORD(wp);
			const layout_t lo = computeLayout();

			if (m_sbTracks != nullptr && reinterpret_cast<HWND>(lp) == m_sbTracks) {
				const RECT rcList = drawerListRect(lo);
				const int page = std::max(1, (int)(rcList.bottom - rcList.top));
				const int row = drawerRowHeight();
				switch (code) {
				case SB_LINEUP:   setDrawerScroll(m_drawerScroll - row); break;
				case SB_LINEDOWN: setDrawerScroll(m_drawerScroll + row); break;
				case SB_PAGEUP:   setDrawerScroll(m_drawerScroll - page); break;
				case SB_PAGEDOWN: setDrawerScroll(m_drawerScroll + page); break;
				case SB_TOP:      setDrawerScroll(0); break;
				case SB_BOTTOM:   setDrawerScroll(INT_MAX / 2); break;
				case SB_THUMBTRACK:
				case SB_THUMBPOSITION: {
					SCROLLINFO si = { sizeof(si), SIF_TRACKPOS };
					if (GetScrollInfo(m_sbTracks, SB_CTL, &si)) setDrawerScroll(si.nTrackPos);
					break;
				}
				default: break;
				}
				return 0;
			}

			switch (code) {
			case SB_LINEUP:   scrollBy(-lo.cellH / 3); break;
			case SB_LINEDOWN: scrollBy(lo.cellH / 3); break;
			case SB_PAGEUP:   scrollBy(-lo.gridH); break;
			case SB_PAGEDOWN: scrollBy(lo.gridH); break;
			case SB_TOP:      setScrollPos(0); break;
			case SB_BOTTOM:   setScrollPos(lo.totalH); break;
			case SB_THUMBTRACK:
			case SB_THUMBPOSITION: {
				SCROLLINFO si = { sizeof(si), SIF_TRACKPOS };
				if (m_sbGrid != nullptr && GetScrollInfo(m_sbGrid, SB_CTL, &si)) setScrollPos(si.nTrackPos);
				break;
			}
			default: break;
			}
			return 0;
		}

		case WM_MOUSEWHEEL: {
			const int delta = GET_WHEEL_DELTA_WPARAM(wp);
			if ((GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0) {
				// Ctrl + wheel zooms through the thumbnail size presets.
				size_t best = 0;
				for (size_t i = 0; i < k_sizePresetCount; ++i) {
					if (k_sizePresets[i] <= m_config.thumbSize) best = i;
				}
				const int step = delta > 0 ? 1 : -1;
				int next = (int)best + step;
				if (next < 0) next = 0;
				if (next >= (int)k_sizePresetCount) next = (int)k_sizePresetCount - 1;
				if (k_sizePresets[next] != m_config.thumbSize) {
					config_t cfg = m_config;
					cfg.thumbSize = k_sizePresets[next];
					setConfigAndRelayout(cfg, true);
				}
				return 0;
			}
			UINT lines = 3;
			SystemParametersInfo(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
			if (lines == 0) lines = 1;
			if (lines > 10) lines = 10;
			const layout_t lo = computeLayout();

			// The wheel sends screen coordinates; whichever region the pointer
			// is over is the one that scrolls.
			POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
			ScreenToClient(m_hwnd, &pt);
			if (lo.haveDrawer && pt.y >= lo.splitTop) {
				const int unit = drawerRowHeight();
				setDrawerScroll(m_drawerScroll - delta * (int)lines * unit / WHEEL_DELTA);
				return 0;
			}

			const int unit = std::max(16, lo.cellH / 3);
			scrollBy(-delta * (int)lines * unit / WHEEL_DELTA);
			return 0;
		}

		case WM_MOUSEMOVE: {
			POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, m_hwnd, 0 };
			TrackMouseEvent(&tme);

			const layout_t lo = computeLayout();

			if (m_dragSplitter) {
				// Dragging up makes the drawer taller.
				const int wantPx = m_dragStartHeight - (pt.y - m_dragStartY);
				config_t cfg = m_config;
				cfg.drawerHeight = (uint32_t)std::max(0, MulDiv(wantPx, 96, m_dpi));
				cfg.sanitize();
				if (cfg.drawerHeight != m_config.drawerHeight) {
					m_config = cfg;
					pushConfigToOwner();
					layoutScrollBars();
					m_bufferDirty = true;
					updateScrollBar();
					updateDrawerScrollBar();
					InvalidateRect(m_hwnd, nullptr, FALSE);
				}
				return 0;
			}

			RECT rcLabel, rcEdit, rcSort, rcCount;
			headerLayout(lo, rcLabel, rcEdit, rcSort, rcCount);
			const bool sortHot = (lo.gridTop > 0) && (pt.y < lo.gridTop)
				&& (PtInRect(&rcSort, pt) != FALSE);

			const size_t trackHover = lo.haveDrawer ? drawerHitTest(lo, pt) : SIZE_MAX;
			if (trackHover != m_drawerHover) {
				m_drawerHover = trackHover;
				invalidateDrawer();
			}

			if (sortHot != m_sortHot) {
				m_sortHot = sortHot;
				InvalidateRect(m_hwnd, &rcSort, FALSE);
			}

			const size_t hit = hitTest(pt);
			if (hit != m_hover) {
				const size_t previous = m_hover;
				m_hover = hit;
				invalidateCell(previous);
				invalidateCell(hit);
			}
			return 0;
		}

		case WM_MOUSELEAVE:
			if (m_hover != SIZE_MAX) {
				const size_t previous = m_hover;
				m_hover = SIZE_MAX;
				invalidateCell(previous);
			}
			if (m_sortHot) {
				m_sortHot = false;
				const layout_t lo = computeLayout();
				RECT rcLabel, rcEdit, rcSort, rcCount;
				headerLayout(lo, rcLabel, rcEdit, rcSort, rcCount);
				InvalidateRect(m_hwnd, &rcSort, FALSE);
			}
			if (m_drawerHover != SIZE_MAX) {
				m_drawerHover = SIZE_MAX;
				invalidateDrawer();
			}
			return 0;

		case WM_LBUTTONUP:
			if (m_dragSplitter) {
				m_dragSplitter = false;
				ReleaseCapture();
			}
			return 0;

		case WM_CAPTURECHANGED:
			m_dragSplitter = false;
			return 0;

		case WM_SETCURSOR:
			if (reinterpret_cast<HWND>(wp) == m_hwnd) {
				POINT pt;
				if (GetCursorPos(&pt)) {
					ScreenToClient(m_hwnd, &pt);
					const layout_t lo = computeLayout();
					if (m_dragSplitter ||
						(lo.haveDrawer && pt.y >= lo.splitTop && pt.y < lo.drawerTop)) {
						SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
						return TRUE;
					}
				}
			}
			break;

		case WM_LBUTTONDOWN:
			onLButtonDown(POINT{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }, (UINT)wp);
			return 0;

		case WM_LBUTTONDBLCLK: {
			POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
			const layout_t lo = computeLayout();
			if (lo.haveDrawer && pt.y >= lo.splitTop) {
				const size_t row = drawerHitTest(lo, pt);
				if (row != SIZE_MAX) playDrawerTrack(row);
				return 0;
			}
			const size_t hit = hitTest(pt);
			if (hit != SIZE_MAX) {
				select(hit, false, false);
				playSelection();
			}
			return 0;
		}

		case WM_MBUTTONUP: {
			POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
			const size_t hit = hitTest(pt);
			if (hit != SIZE_MAX) {
				select(hit, false, false);
				playSelection();
			}
			return 0;
		}

		case WM_RBUTTONUP:
			onRButtonUp(POINT{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) });
			return 0;

		case WM_CONTEXTMENU: {
			POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
			if (pt.x == -1 && pt.y == -1) {
				// keyboard-invoked
				const layout_t lo = computeLayout();
				RECT rc = m_focus < viewCount() ? cellRect(lo, m_focus) : RECT{ 0, lo.gridTop, 0, 0 };
				pt.x = rc.left + 16;
				pt.y = rc.top + 16;
				ClientToScreen(m_hwnd, &pt);
				showContextMenu(pt);
			}
			return 0;
		}

		case WM_SETFOCUS:
		case WM_KILLFOCUS:
			invalidateCell(m_focus);
			return 0;

		case WM_GETDLGCODE:
			return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS;

		case WM_KEYDOWN:
			onKeyDown((UINT)wp);
			return 0;

		case WM_CHAR:
			onChar((wchar_t)wp);
			return 0;

		case WM_DPICHANGED_AFTERPARENT:
			m_dpi = dpiOf(m_hwnd);
			m_sbW = std::max(10, GetSystemMetrics(SM_CXVSCROLL));
			m_drawerCover.reset();
			m_drawerCoverBox = 0;
			releaseFonts();
			ensureFonts();
			if (m_edit != nullptr && m_fontNormal != nullptr) {
				SendMessageW(m_edit, WM_SETFONT, reinterpret_cast<WPARAM>(m_fontNormal), TRUE);
			}
			dropArtwork();
			layoutHeaderControls();
			layoutScrollBars();
			m_bufferDirty = true;
			updateScrollBar();
			updateDrawerScrollBar();
			InvalidateRect(m_hwnd, nullptr, FALSE);
			return 0;

		default:
			break;
		}

		handled = false;
		return 0;
	}

	// =====================================================================
	// Colors, fonts, buffers
	// =====================================================================

	void grid_window::releaseBrushes() {
		HBRUSH* all[] = {
			&m_brBack, &m_brField, &m_brHeader, &m_brLine, &m_brPlaceholder,
			&m_brPlaceholderEdge, &m_brSel, &m_brSelHot, &m_brHot,
			&m_brSelEdge, &m_brFocusEdge, &m_brSortHot
		};
		for (HBRUSH* b : all) {
			if (*b != nullptr) { DeleteObject(*b); *b = nullptr; }
		}
	}

	void grid_window::refreshColors() {
		if (m_callback.is_valid()) {
			m_clrText = m_callback->query_std_color(ui_color_text);
			m_clrBack = m_callback->query_std_color(ui_color_background);
			m_clrAccent = m_callback->query_std_color(ui_color_selection);
		} else {
			m_clrText = GetSysColor(COLOR_WINDOWTEXT);
			m_clrBack = GetSysColor(COLOR_WINDOW);
			m_clrAccent = GetSysColor(COLOR_HIGHLIGHT);
		}
		m_clrDim = blend(m_clrText, m_clrBack, 58);

		// Every brush the paint path needs, created once instead of per cell.
		releaseBrushes();
		m_brBack = CreateSolidBrush(m_clrBack);
		m_brField = CreateSolidBrush(blend(m_clrText, m_clrBack, 8));
		m_brHeader = CreateSolidBrush(blend(m_clrText, m_clrBack, 4));
		m_brLine = CreateSolidBrush(blend(m_clrText, m_clrBack, 20));
		m_brPlaceholder = CreateSolidBrush(blend(m_clrText, m_clrBack, 10));
		m_brPlaceholderEdge = CreateSolidBrush(blend(m_clrText, m_clrBack, 22));
		m_brSel = CreateSolidBrush(blend(m_clrAccent, m_clrBack, 32));
		m_brSelHot = CreateSolidBrush(blend(m_clrAccent, m_clrBack, 42));
		m_brHot = CreateSolidBrush(blend(m_clrAccent, m_clrBack, 14));
		m_brSelEdge = CreateSolidBrush(blend(m_clrAccent, m_clrBack, 85));
		m_brFocusEdge = CreateSolidBrush(blend(m_clrText, m_clrBack, 45));
		m_brSortHot = CreateSolidBrush(blend(m_clrText, m_clrBack, 12));
	}

	void grid_window::ensureFonts() {
		if (m_fontNormal != nullptr) return;

		HFONT base = nullptr;
		if (m_callback.is_valid()) base = m_callback->query_font_ex(ui_font_lists);
		if (base == nullptr && m_callback.is_valid()) base = m_callback->query_font_ex(ui_font_default);

		LOGFONTW lf = {};
		if (base != nullptr && GetObjectW(base, sizeof(lf), &lf) == sizeof(lf)) {
			// got it
		} else {
			NONCLIENTMETRICSW ncm = { sizeof(ncm) };
			if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
				lf = ncm.lfMessageFont;
			} else {
				lstrcpynW(lf.lfFaceName, L"Segoe UI", LF_FACESIZE);
				lf.lfHeight = -12;
			}
		}

		LOGFONTW lfBold = lf;
		lfBold.lfWeight = FW_SEMIBOLD;

		m_fontNormal = CreateFontIndirectW(&lf);
		m_fontBold = CreateFontIndirectW(&lfBold);

		HDC dc = GetDC(m_hwnd);
		if (dc != nullptr) {
			HGDIOBJ old = SelectObject(dc, m_fontNormal);
			TEXTMETRICW tm = {};
			GetTextMetricsW(dc, &tm);
			m_lineH = tm.tmHeight + 2;
			SelectObject(dc, old);
			ReleaseDC(m_hwnd, dc);
		}
		if (m_lineH < 10) m_lineH = 14;
	}

	void grid_window::releaseFonts() {
		if (m_fontNormal != nullptr) { DeleteObject(m_fontNormal); m_fontNormal = nullptr; }
		if (m_fontBold != nullptr) { DeleteObject(m_fontBold); m_fontBold = nullptr; }
		if (m_fontGlyph != nullptr) { DeleteObject(m_fontGlyph); m_fontGlyph = nullptr; }
		m_glyphSize = 0;
	}

	void grid_window::releaseBackBuffer() {
		if (m_memDC != nullptr) {
			if (m_memBmpOld != nullptr) SelectObject(m_memDC, m_memBmpOld);
			DeleteDC(m_memDC);
			m_memDC = nullptr;
			m_memBmpOld = nullptr;
		}
		if (m_memBmp != nullptr) {
			DeleteObject(m_memBmp);
			m_memBmp = nullptr;
		}
		m_memCX = m_memCY = 0;
		m_bufferDirty = true;
	}

	void grid_window::ensureBackBuffer(int cx, int cy) {
		if (m_memDC != nullptr && cx <= m_memCX && cy <= m_memCY) return;
		releaseBackBuffer();
		if (cx <= 0 || cy <= 0) return;

		HDC screen = GetDC(m_hwnd);
		if (screen == nullptr) return;
		m_memDC = CreateCompatibleDC(screen);
		if (m_memDC != nullptr) {
			m_memBmp = CreateCompatibleBitmap(screen, cx, cy);
			if (m_memBmp != nullptr) {
				m_memBmpOld = (HBITMAP)SelectObject(m_memDC, m_memBmp);
				m_memCX = cx;
				m_memCY = cy;
			} else {
				DeleteDC(m_memDC);
				m_memDC = nullptr;
			}
		}
		ReleaseDC(m_hwnd, screen);
		m_bufferDirty = true;
	}

	void grid_window::onColorsChanged() {
		refreshColors();
		dropThumbs();      // the cell background is baked into each thumbnail
		if (m_hwnd != nullptr) {
			if (m_callback.is_valid()) {
				SetWindowTheme(m_hwnd, m_callback->is_dark_mode() ? L"DarkMode_Explorer" : nullptr, nullptr);
				if (m_edit != nullptr) {
					SetWindowTheme(m_edit, m_callback->is_dark_mode() ? L"DarkMode_CFD" : nullptr, nullptr);
				}
				ensureScrollBars();   // re-themes the two scrollbars
			}
			m_bufferDirty = true;
			InvalidateRect(m_hwnd, nullptr, FALSE);
		}
	}

	void grid_window::onFontChanged() {
		releaseFonts();
		ensureFonts();
		if (m_hwnd != nullptr) {
			if (m_edit != nullptr && m_fontNormal != nullptr) {
				SendMessageW(m_edit, WM_SETFONT, reinterpret_cast<WPARAM>(m_fontNormal), TRUE);
			}
			layoutHeaderControls();
			m_bufferDirty = true;
			updateScrollBar();
			InvalidateRect(m_hwnd, nullptr, FALSE);
		}
	}

	// =====================================================================
	// Header bar
	// =====================================================================

	int grid_window::headerHeight() const {
		if (!m_config.showHeader) return 0;
		const int pad = MulDiv(6, m_dpi, 96);
		const int fieldH = m_lineH + MulDiv(8, m_dpi, 96);
		return fieldH + 2 * pad + 1;
	}

	void grid_window::headerLayout(const layout_t& lo, RECT& rcLabel, RECT& rcEdit,
		RECT& rcSort, RECT& rcCount) const {

		const int pad = MulDiv(6, m_dpi, 96);
		const int fieldH = m_lineH + MulDiv(8, m_dpi, 96);
		const int top = pad;
		const int bottom = top + fieldH;
		// Right-align with the grid, not the window, so the sort button lines
		// up with the scrollbar column below it.
		const int w = std::max(lo.gridRight, MulDiv(120, m_dpi, 96));

		const int labelW = MulDiv(40, m_dpi, 96);
		rcLabel.left = pad;
		rcLabel.top = top;
		rcLabel.right = pad + labelW;
		rcLabel.bottom = bottom;

		const int sortW = MulDiv(170, m_dpi, 96);
		int sortLeft = w - pad - sortW;
		if (sortLeft < rcLabel.right + MulDiv(70, m_dpi, 96)) {
			sortLeft = rcLabel.right + MulDiv(70, m_dpi, 96);
		}
		rcSort.left = sortLeft;
		rcSort.top = top;
		rcSort.right = w - pad;
		rcSort.bottom = bottom;
		if (rcSort.right < rcSort.left) rcSort.right = rcSort.left;

		const int editMax = MulDiv(260, m_dpi, 96);
		int editRight = rcLabel.right + editMax;
		if (editRight > rcSort.left - 2 * pad) editRight = rcSort.left - 2 * pad;
		if (editRight < rcLabel.right + MulDiv(60, m_dpi, 96)) {
			editRight = rcLabel.right + MulDiv(60, m_dpi, 96);
		}
		rcEdit.left = rcLabel.right;
		rcEdit.top = top;
		rcEdit.right = editRight;
		rcEdit.bottom = bottom;

		rcCount.left = rcEdit.right + 2 * pad;
		rcCount.top = top;
		rcCount.right = rcSort.left - pad;
		rcCount.bottom = bottom;
	}

	void grid_window::ensureHeaderControls() {
		if (m_hwnd == nullptr) return;

		if (m_config.showHeader) {
			if (m_edit != nullptr) return;
			m_edit = CreateWindowExW(0, L"EDIT", L"",
				WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_LEFT,
				0, 0, 0, 0, m_hwnd, reinterpret_cast<HMENU>((UINT_PTR)IDC_EDIT_FILTER),
				core_api::get_my_instance(), nullptr);
			if (m_edit == nullptr) return;

			SetWindowLongPtrW(m_edit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
			m_editProcOld = reinterpret_cast<WNDPROC>(
				SetWindowLongPtrW(m_edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&grid_window::editProc)));
			if (m_fontNormal != nullptr) {
				SendMessageW(m_edit, WM_SETFONT, reinterpret_cast<WPARAM>(m_fontNormal), TRUE);
			}
			if (m_callback.is_valid() && m_callback->is_dark_mode()) {
				SetWindowTheme(m_edit, L"DarkMode_CFD", nullptr);
			}
		} else if (m_edit != nullptr) {
			if (m_editProcOld != nullptr) {
				SetWindowLongPtrW(m_edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(m_editProcOld));
				m_editProcOld = nullptr;
			}
			SetWindowLongPtrW(m_edit, GWLP_USERDATA, 0);
			DestroyWindow(m_edit);
			m_edit = nullptr;
			if (!m_filter.is_empty()) {
				m_filter.reset();
				rebuildView(true);
			}
		}
	}

	void grid_window::layoutHeaderControls() {
		if (m_edit == nullptr) return;
		const layout_t lo = computeLayout();
		RECT rcLabel, rcEdit, rcSort, rcCount;
		headerLayout(lo, rcLabel, rcEdit, rcSort, rcCount);
		// Leave a pixel for the frame drawn around the field.
		SetWindowPos(m_edit, nullptr,
			rcEdit.left + 3, rcEdit.top + 2,
			std::max(0L, rcEdit.right - rcEdit.left - 6), std::max(0L, rcEdit.bottom - rcEdit.top - 4),
			SWP_NOZORDER | SWP_NOACTIVATE);
	}

	void grid_window::ensureScrollBars() {
		if (m_hwnd == nullptr) return;
		const DWORD style = WS_CHILD | WS_VISIBLE | SBS_VERT;
		if (m_sbGrid == nullptr) {
			m_sbGrid = CreateWindowExW(0, L"SCROLLBAR", L"", style, 0, 0, 0, 0, m_hwnd,
				reinterpret_cast<HMENU>((UINT_PTR)IDC_SB_GRID), core_api::get_my_instance(), nullptr);
		}
		if (m_sbTracks == nullptr) {
			m_sbTracks = CreateWindowExW(0, L"SCROLLBAR", L"", style, 0, 0, 0, 0, m_hwnd,
				reinterpret_cast<HMENU>((UINT_PTR)IDC_SB_TRACKS), core_api::get_my_instance(), nullptr);
		}
		const bool dark = m_callback.is_valid() && m_callback->is_dark_mode();
		if (m_sbGrid != nullptr) SetWindowTheme(m_sbGrid, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
		if (m_sbTracks != nullptr) SetWindowTheme(m_sbTracks, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
	}

	void grid_window::layoutScrollBars() {
		if (m_hwnd == nullptr) return;
		const layout_t lo = computeLayout();

		if (m_sbGrid != nullptr) {
			const bool on = lo.gridH > 0 && lo.sbW > 0;
			if (on) {
				SetWindowPos(m_sbGrid, nullptr, lo.gridRight, lo.gridTop, lo.sbW, lo.gridH,
					SWP_NOZORDER | SWP_NOACTIVATE);
			}
			ShowWindow(m_sbGrid, on ? SW_SHOWNA : SW_HIDE);
		}

		if (m_sbTracks != nullptr) {
			const RECT rcList = drawerListRect(lo);
			const bool on = lo.haveDrawer && rcList.bottom > rcList.top && lo.sbW > 0;
			if (on) {
				SetWindowPos(m_sbTracks, nullptr, lo.gridRight, rcList.top,
					lo.sbW, (int)(rcList.bottom - rcList.top), SWP_NOZORDER | SWP_NOACTIVATE);
			}
			ShowWindow(m_sbTracks, on ? SW_SHOWNA : SW_HIDE);
		}
	}

	void grid_window::drawHeader(HDC dc, const layout_t& lo) {
		RECT rcHdr = { 0, 0, lo.clientW, lo.gridTop };
		FillRect(dc, &rcHdr, m_brHeader);
		RECT rcLine = { 0, lo.gridTop - 1, lo.clientW, lo.gridTop };
		FillRect(dc, &rcLine, m_brLine);

		RECT rcLabel, rcEdit, rcSort, rcCount;
		headerLayout(lo, rcLabel, rcEdit, rcSort, rcCount);

		HGDIOBJ old = SelectObject(dc, m_fontNormal);

		SetTextColor(dc, m_clrDim);
		DrawTextW(dc, L"Filter", 6, &rcLabel,
			DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);

		// A 1px frame around the (borderless) edit control.
		FillRect(dc, &rcEdit, m_brField);
		FrameRect(dc, &rcEdit, m_brLine);

		if (rcCount.right > rcCount.left) {
			pfc::string8 text;
			if (m_loading) {
				text = "loading\xE2\x80\xA6";
			} else {
				text << m_view.size() << (m_view.size() == 1 ? " album" : " albums");
				if (m_view.size() != m_albums.size()) text << " of " << m_albums.size();
			}
			SetTextColor(dc, m_clrDim);
			const std::wstring w = widen(text);
			DrawTextW(dc, w.c_str(), (int)w.size(), &rcCount,
				DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX | DT_END_ELLIPSIS);
		}

		if (m_sortHot) FillRect(dc, &rcSort, m_brSortHot);
		FrameRect(dc, &rcSort, m_brLine);

		pfc::string8 sortText;
		sortText << "Sort: " << sortModeShortName(m_config.sortMode);
		if (m_config.sortReverse) sortText << " \xE2\x86\x91";   // up arrow = reversed
		const std::wstring ws = widen(sortText);
		RECT rcSortText = rcSort;
		rcSortText.left += MulDiv(8, m_dpi, 96);
		rcSortText.right -= MulDiv(18, m_dpi, 96);
		SetTextColor(dc, m_clrText);
		DrawTextW(dc, ws.c_str(), (int)ws.size(), &rcSortText,
			DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);

		RECT rcChevron = rcSort;
		rcChevron.left = rcSort.right - MulDiv(18, m_dpi, 96);
		SetTextColor(dc, m_clrDim);
		DrawTextW(dc, L"\x25BE", 1, &rcChevron,
			DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);

		SelectObject(dc, old);
	}

	void grid_window::showSortMenu() {
		const layout_t lo = computeLayout();
		RECT rcLabel, rcEdit, rcSort, rcCount;
		headerLayout(lo, rcLabel, rcEdit, rcSort, rcCount);

		HMENU menu = CreatePopupMenu();
		if (menu == nullptr) return;
		for (uint32_t i = 0; i < sort_mode_total; ++i) {
			AppendMenuW(menu, MF_STRING | (m_config.sortMode == i ? MF_CHECKED : 0),
				IDC_SORT_BASE + i, widen(sortModeName(i)).c_str());
		}
		AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		AppendMenuW(menu, MF_STRING | (m_config.sortReverse ? MF_CHECKED : 0),
			IDC_SORT_REVERSE, L"Reverse order");

		POINT pt = { rcSort.left, rcSort.bottom };
		ClientToScreen(m_hwnd, &pt);
		const int cmd = (int)TrackPopupMenuEx(menu,
			TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
			pt.x, pt.y, m_hwnd, nullptr);
		DestroyMenu(menu);

		if (cmd >= IDC_SORT_BASE && cmd < IDC_SORT_BASE + (int)sort_mode_total) {
			config_t cfg = m_config;
			cfg.sortMode = (uint32_t)(cmd - IDC_SORT_BASE);
			setConfigAndRelayout(cfg, false);
		} else if (cmd == IDC_SORT_REVERSE) {
			config_t cfg = m_config;
			cfg.sortReverse = !cfg.sortReverse;
			setConfigAndRelayout(cfg, false);
		}
	}

	// =====================================================================
	// The filtered view
	// =====================================================================

	void grid_window::rebuildView(bool keepSelection) {
		std::vector<size_t> selectedReal;
		size_t focusReal = SIZE_MAX;
		if (keepSelection) {
			for (size_t v = 0; v < m_view.size(); ++v) {
				if (v < m_selected.size() && m_selected[v]) selectedReal.push_back(m_view[v]);
			}
			if (m_focus < m_view.size()) focusReal = m_view[m_focus];
		}

		for (album_t& a : m_albums) a.viewPos = SIZE_MAX;
		m_view.clear();
		m_view.reserve(m_albums.size());

		// Space-separated words, all of which must appear somewhere in the tile.
		std::vector<std::string> tokens;
		{
			const char* p = m_filter.c_str();
			while (*p != 0) {
				while (*p == ' ') ++p;
				const char* start = p;
				while (*p != 0 && *p != ' ') ++p;
				if (p > start) tokens.emplace_back(start, (size_t)(p - start));
			}
		}

		for (size_t i = 0; i < m_albums.size(); ++i) {
			album_t& a = m_albums[i];
			bool match = true;
			for (const std::string& t : tokens) {
				if (strstr(a.filterKey.c_str(), t.c_str()) == nullptr) { match = false; break; }
			}
			if (!match) continue;
			a.viewPos = m_view.size();
			m_view.push_back(i);
		}

		m_selected.assign(m_view.size(), false);
		m_hover = SIZE_MAX;
		m_focus = SIZE_MAX;
		m_anchor = SIZE_MAX;

		if (keepSelection) {
			for (size_t real : selectedReal) {
				const size_t v = m_albums[real].viewPos;
				if (v != SIZE_MAX) m_selected[v] = true;
			}
			if (focusReal != SIZE_MAX) {
				const size_t v = m_albums[focusReal].viewPos;
				if (v != SIZE_MAX) { m_focus = v; m_anchor = v; }
			}
		}

		m_bufferDirty = true;
		updateScrollBar();
		if (m_focus != SIZE_MAX) ensureVisible(m_focus);
		if (m_hwnd != nullptr) InvalidateRect(m_hwnd, nullptr, FALSE);
	}

	void grid_window::applyFilterFromEdit() {
		pfc::string8 needle;
		if (m_edit != nullptr) {
			const int len = GetWindowTextLengthW(m_edit);
			if (len > 0) {
				std::wstring buf((size_t)len + 1, L'\0');
				const int got = GetWindowTextW(m_edit, &buf[0], len + 1);
				buf.resize((size_t)std::max(0, got));
				if (!buf.empty()) {
					pfc::stringcvt::string_utf8_from_wide utf8(buf.c_str(), buf.size());
					pfc::stringToLowerAppend(needle, utf8.get_ptr(), SIZE_MAX);
				}
			}
		}
		if (strcmp(needle.c_str(), m_filter.c_str()) == 0) return;
		m_filter = needle;
		m_scrollPos = 0;
		rebuildView(true);
	}

	// =====================================================================
	// Layout
	// =====================================================================

	grid_window::layout_t grid_window::computeLayout() const {
		layout_t lo;
		RECT rc = {};
		GetClientRect(m_hwnd, &rc);
		lo.clientW = rc.right - rc.left;
		lo.clientH = rc.bottom - rc.top;

		lo.sbW = m_sbW;
		lo.gridRight = std::max(0, lo.clientW - lo.sbW);
		lo.gridTop = std::min(headerHeight(), lo.clientH);

		// The drawer takes the bottom of the window, but never so much that the
		// grid has no room left.
		lo.splitTop = lo.clientH;
		lo.drawerTop = lo.clientH;
		lo.haveDrawer = false;
		if (m_config.showDrawer) {
			const int splitH = MulDiv(k_splitH, m_dpi, 96);
			const int minDrawer = MulDiv(110, m_dpi, 96);
			const int minGrid = MulDiv(80, m_dpi, 96);
			const int room = lo.clientH - lo.gridTop - splitH - minGrid;
			if (room >= minDrawer) {
				int want = MulDiv((int)m_config.drawerHeight, m_dpi, 96);
				if (want > room) want = room;
				if (want < minDrawer) want = minDrawer;
				lo.splitTop = lo.clientH - want - splitH;
				lo.drawerTop = lo.splitTop + splitH;
				lo.haveDrawer = true;
			}
		}
		lo.gridH = std::max(0, lo.splitTop - lo.gridTop);

		lo.artSize = MulDiv((int)m_config.thumbSize, m_dpi, 96);
		if (lo.artSize < 32) lo.artSize = 32;

		int lines = 0;
		if (m_config.showTitle) ++lines;
		if (m_config.showArtist) ++lines;
		if (m_config.showDate) ++lines;
		lo.textH = lines > 0 ? (lines * m_lineH + k_textGap) : 0;

		lo.cellW = lo.artSize + 2 * k_padX;
		lo.cellH = lo.artSize + lo.textH + 2 * k_padY;

		lo.columns = lo.gridRight / lo.cellW;
		if (lo.columns < 1) lo.columns = 1;

		const size_t count = m_view.size();
		lo.rows = count > 0 ? (int)((count + lo.columns - 1) / lo.columns) : 0;
		lo.originX = (lo.gridRight - lo.columns * lo.cellW) / 2;
		if (lo.originX < 0) lo.originX = 0;
		lo.totalH = lo.rows > 0 ? lo.rows * lo.cellH + 2 * k_marginY : 0;
		return lo;
	}

	RECT grid_window::cellRect(const layout_t& lo, size_t viewIndex) const {
		const int col = (int)(viewIndex % (size_t)lo.columns);
		const int row = (int)(viewIndex / (size_t)lo.columns);
		RECT rc;
		rc.left = lo.originX + col * lo.cellW;
		rc.top = lo.gridTop + k_marginY + row * lo.cellH - m_scrollPos;
		rc.right = rc.left + lo.cellW;
		rc.bottom = rc.top + lo.cellH;
		return rc;
	}

	//! The tiles currently inside the viewport. An empty range comes back as
	//! first > last, which every caller loops over harmlessly.
	void grid_window::visibleRange(const layout_t& lo, size_t& first, size_t& last) const {
		first = 1;
		last = 0;
		if (m_view.empty() || lo.rows <= 0 || lo.cellH <= 0) return;

		int firstRow = (m_scrollPos - k_marginY) / lo.cellH;
		if (firstRow < 0) firstRow = 0;
		int lastRow = (m_scrollPos + lo.gridH - k_marginY) / lo.cellH;
		if (lastRow > lo.rows - 1) lastRow = lo.rows - 1;
		if (lastRow < firstRow) lastRow = firstRow;

		first = (size_t)firstRow * (size_t)lo.columns;
		if (first >= m_view.size()) { first = 1; last = 0; return; }
		const size_t end = std::min(m_view.size(), (size_t)(lastRow + 1) * (size_t)lo.columns);
		last = end - 1;
	}

	void grid_window::updateScrollBar() {
		if (m_hwnd == nullptr) return;
		const layout_t lo = computeLayout();

		if (m_sbGrid == nullptr) return;

		// SIF_DISABLENOSCROLL keeps the bar in place when the content fits.
		// Letting it come and go would change the grid width, which changes the
		// column count, which can change whether a bar is needed at all.
		SCROLLINFO si = { sizeof(si) };
		si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
		si.nMin = 0;
		si.nMax = lo.totalH > 0 ? lo.totalH - 1 : 0;
		si.nPage = lo.gridH > 0 ? (UINT)lo.gridH : 1;

		const int maxScroll = std::max(0, lo.totalH - lo.gridH);
		if (m_scrollPos > maxScroll) { m_scrollPos = maxScroll; m_bufferDirty = true; }
		if (m_scrollPos < 0) { m_scrollPos = 0; m_bufferDirty = true; }
		si.nPos = m_scrollPos;

		SetScrollInfo(m_sbGrid, SB_CTL, &si, TRUE);
	}

	void grid_window::setScrollPos(int pos, bool redraw) {
		const layout_t lo = computeLayout();
		const int maxScroll = std::max(0, lo.totalH - lo.gridH);
		if (pos < 0) pos = 0;
		if (pos > maxScroll) pos = maxScroll;
		if (pos == m_scrollPos) return;
		const int delta = pos - m_scrollPos;
		m_scrollPos = pos;

		if (m_sbGrid != nullptr) {
			SCROLLINFO si = { sizeof(si) };
			si.fMask = SIF_POS;
			si.nPos = m_scrollPos;
			SetScrollInfo(m_sbGrid, SB_CTL, &si, TRUE);
		}

		// While the view is moving, take artwork the core already has decoded
		// but do not queue fresh loads; catch up once scrolling settles.
		m_scrollBusy = true;
		SetTimer(m_hwnd, TIMER_ART, 110, nullptr);

		if (!redraw) {
			m_bufferDirty = true;
			return;
		}

		// Only the grid region moves; the header and the drawer stay put.
		RECT rcGrid = { 0, lo.gridTop, lo.clientW, lo.splitTop };
		const int step = delta > 0 ? delta : -delta;

		if (m_memDC != nullptr && !m_bufferDirty && lo.gridH > 0 && step < lo.gridH) {
			// Shift what we already rendered instead of redrawing it: the back
			// buffer and the window move together, and only the strip that
			// came into view gets painted.
			const int keep = lo.gridH - step;
			const int dstY = delta > 0 ? lo.gridTop : lo.gridTop + step;
			const int srcY = delta > 0 ? lo.gridTop + step : lo.gridTop;
			BitBlt(m_memDC, 0, dstY, lo.clientW, keep, m_memDC, 0, srcY, SRCCOPY);
			ScrollWindowEx(m_hwnd, 0, -delta, &rcGrid, &rcGrid, nullptr, nullptr, SW_INVALIDATE);
		} else {
			m_bufferDirty = true;
			InvalidateRect(m_hwnd, &rcGrid, FALSE);
		}

		refreshHoverFromCursor();
	}

	void grid_window::scrollBy(int delta) {
		setScrollPos(m_scrollPos + delta);
	}

	size_t grid_window::hitTest(POINT pt) const {
		if (m_view.empty()) return SIZE_MAX;
		const layout_t lo = computeLayout();
		if (pt.y < lo.gridTop || pt.y >= lo.splitTop) return SIZE_MAX;
		if (pt.x < lo.originX || pt.x >= lo.gridRight) return SIZE_MAX;
		const int col = (pt.x - lo.originX) / lo.cellW;
		if (col < 0 || col >= lo.columns) return SIZE_MAX;
		const int y = pt.y - lo.gridTop + m_scrollPos - k_marginY;
		if (y < 0) return SIZE_MAX;
		const int row = y / lo.cellH;
		if (row < 0 || row >= lo.rows) return SIZE_MAX;
		const size_t index = (size_t)row * (size_t)lo.columns + (size_t)col;
		if (index >= m_view.size()) return SIZE_MAX;
		return index;
	}

	void grid_window::refreshHoverFromCursor() {
		if (m_hwnd == nullptr) return;
		POINT pt;
		if (!GetCursorPos(&pt)) return;
		const bool ours = (WindowFromPoint(pt) == m_hwnd);
		ScreenToClient(m_hwnd, &pt);
		const size_t hit = ours ? hitTest(pt) : SIZE_MAX;
		if (hit != m_hover) {
			const size_t previous = m_hover;
			m_hover = hit;
			invalidateCell(previous);
			invalidateCell(hit);
		}
	}

	void grid_window::ensureVisible(size_t viewIndex) {
		if (viewIndex >= m_view.size()) return;
		const layout_t lo = computeLayout();
		const int row = (int)(viewIndex / (size_t)lo.columns);
		const int top = k_marginY + row * lo.cellH;
		const int bottom = top + lo.cellH;
		if (top < m_scrollPos) setScrollPos(top - k_marginY);
		else if (bottom > m_scrollPos + lo.gridH) setScrollPos(bottom - lo.gridH + k_marginY);
	}

	void grid_window::invalidateCell(size_t viewIndex) {
		if (m_hwnd == nullptr || viewIndex >= m_view.size()) return;
		const layout_t lo = computeLayout();
		RECT rc = cellRect(lo, viewIndex);
		if (rc.bottom <= lo.gridTop || rc.top >= lo.splitTop) return;
		if (rc.top < lo.gridTop) rc.top = lo.gridTop;
		if (rc.bottom > lo.splitTop) rc.bottom = lo.splitTop;
		InvalidateRect(m_hwnd, &rc, FALSE);
	}

	void grid_window::invalidateDrawer() {
		if (m_hwnd == nullptr) return;
		const layout_t lo = computeLayout();
		if (!lo.haveDrawer) return;
		RECT rc = { 0, lo.splitTop, lo.clientW, lo.clientH };
		InvalidateRect(m_hwnd, &rc, FALSE);
	}

	// =====================================================================
	// Painting
	// =====================================================================

	void grid_window::onPaint() {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(m_hwnd, &ps);
		if (dc == nullptr) return;

		RECT rcClient = {};
		GetClientRect(m_hwnd, &rcClient);
		const int cx = rcClient.right, cy = rcClient.bottom;

		ensureBackBuffer(cx, cy);
		HDC target = m_memDC != nullptr ? m_memDC : dc;

		// Normally only the strip Windows asked for is redrawn; after a resize
		// or a reallocation the buffer holds nothing we can reuse.
		RECT rcDirty = ps.rcPaint;
		if (m_memDC == nullptr || m_bufferDirty) rcDirty = rcClient;
		m_bufferDirty = false;

		if (rcDirty.left < 0) rcDirty.left = 0;
		if (rcDirty.top < 0) rcDirty.top = 0;
		if (rcDirty.right > cx) rcDirty.right = cx;
		if (rcDirty.bottom > cy) rcDirty.bottom = cy;
		if (rcDirty.right <= rcDirty.left || rcDirty.bottom <= rcDirty.top) {
			EndPaint(m_hwnd, &ps);
			return;
		}

		const layout_t lo = computeLayout();
		updateDrawer();

		// Ask for the covers of everything on screen before drawing, so cache
		// hits land in this very frame.
		size_t visFirst = 1, visLast = 0;
		visibleRange(lo, visFirst, visLast);
		requestArt(lo, visFirst, visLast);

		HRGN clip = CreateRectRgn(rcDirty.left, rcDirty.top, rcDirty.right, rcDirty.bottom);
		SelectClipRgn(target, clip);

		FillRect(target, &rcDirty, m_brBack);
		SetBkMode(target, TRANSPARENT);

		if (lo.gridTop > 0 && rcDirty.top < lo.gridTop) drawHeader(target, lo);

		if (lo.haveDrawer && rcDirty.bottom > lo.splitTop) drawDrawer(target, lo);

		// Cells must never spill into the header or the drawer, so clip them to
		// the grid band. An empty band means there is nothing to draw at all -
		// CreateRectRgn would otherwise normalise an inverted rectangle and let
		// tiles paint over the drawer.
		const LONG bandTop = std::max<LONG>(rcDirty.top, lo.gridTop);
		const LONG bandBottom = std::min<LONG>(rcDirty.bottom, lo.splitTop);
		HRGN gridClip = nullptr;
		if (bandBottom > bandTop) {
			gridClip = CreateRectRgn(rcDirty.left, bandTop, rcDirty.right, bandBottom);
			SelectClipRgn(target, gridClip);

			if (m_view.empty()) {
				drawStatusText(target, rcClient, lo);
			} else {
				const bool windowFocused = (GetFocus() == m_hwnd);

				int relTop = (int)bandTop - lo.gridTop + m_scrollPos - k_marginY;
				int relBottom = (int)bandBottom - lo.gridTop + m_scrollPos - k_marginY;
				if (relTop < 0) relTop = 0;
				if (relBottom > 0) {
					int firstRow = relTop / lo.cellH;
					int lastRow = (relBottom - 1) / lo.cellH;
					if (lastRow > lo.rows - 1) lastRow = lo.rows - 1;
					for (int row = firstRow; row <= lastRow; ++row) {
						size_t i = (size_t)row * (size_t)lo.columns;
						const size_t end = std::min(m_view.size(), i + (size_t)lo.columns);
						for (; i < end; ++i) drawCell(target, lo, i, cellRect(lo, i), windowFocused);
					}
				}
			}
		}

		SelectClipRgn(target, nullptr);
		if (gridClip != nullptr) DeleteObject(gridClip);
		DeleteObject(clip);

		if (m_memDC != nullptr) {
			BitBlt(dc, rcDirty.left, rcDirty.top,
				rcDirty.right - rcDirty.left, rcDirty.bottom - rcDirty.top,
				m_memDC, rcDirty.left, rcDirty.top, SRCCOPY);
		}

		EndPaint(m_hwnd, &ps);
	}

	//! Turns a decoded cover into a GDI bitmap at exactly the size it will be
	//! drawn at. Resampling once per album beats resampling every frame, which
	//! is what made fast scrolling crawl.
	bool grid_window::renderCover(fb2k::imageRef image, int box, gdi_bitmap& out) {
		if (image.is_empty() || box < 1) return false;

		Gdiplus::Image* img = (Gdiplus::Image*)image->getNative();
		if (img == nullptr) return false;
		const UINT iw = img->GetWidth(), ih = img->GetHeight();
		if (iw == 0 || ih == 0) return false;

		const double scale = std::min((double)box / (double)iw, (double)box / (double)ih);
		int w = (int)(iw * scale + 0.5), h = (int)(ih * scale + 0.5);
		if (w < 1) w = 1;
		if (h < 1) h = 1;

		BITMAPINFO bi = {};
		bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bi.bmiHeader.biWidth = w;
		bi.bmiHeader.biHeight = -h;        // top-down
		bi.bmiHeader.biPlanes = 1;
		bi.bmiHeader.biBitCount = 32;
		bi.bmiHeader.biCompression = BI_RGB;

		void* bits = nullptr;
		HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
		if (bmp == nullptr) return false;

		HDC mdc = CreateCompatibleDC(nullptr);
		if (mdc == nullptr) { DeleteObject(bmp); return false; }
		HGDIOBJ oldBmp = SelectObject(mdc, bmp);
		{
			// Covers with transparency composite onto the panel background.
			RECT rc = { 0, 0, w, h };
			FillRect(mdc, &rc, m_brBack);

			Gdiplus::Graphics g(mdc);
			g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
			g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
			g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
			g.DrawImage(img, Gdiplus::Rect(0, 0, w, h));
			g.Flush(Gdiplus::FlushIntentionSync);
		}
		SelectObject(mdc, oldBmp);
		DeleteDC(mdc);

		out.assign(bmp, w, h);
		return true;
	}

	void grid_window::ensureThumb(album_t& a, int artSize) {
		if (a.image.is_empty()) return;
		if (a.thumb.valid() && a.thumbBox == (uint32_t)artSize) return;
		if (renderCover(a.image, artSize, a.thumb)) a.thumbBox = (uint32_t)artSize;
	}

	void grid_window::drawCell(HDC dc, const layout_t& lo, size_t viewIndex,
		const RECT& rcCell, bool windowFocused) {

		album_t& a = at(viewIndex);

		const bool selected = viewIndex < m_selected.size() && m_selected[viewIndex];
		const bool focused = (viewIndex == m_focus) && windowFocused;
		const bool hovered = (viewIndex == m_hover);

		RECT rcFill = rcCell;
		InflateRect(&rcFill, -2, -2);

		if (selected) FillRect(dc, &rcFill, hovered ? m_brSelHot : m_brSel);
		else if (hovered) FillRect(dc, &rcFill, m_brHot);

		if (selected) FrameRect(dc, &rcFill, m_brSelEdge);
		if (focused) {
			RECT rcFocus = rcFill;
			InflateRect(&rcFocus, -1, -1);
			FrameRect(dc, &rcFocus, m_brFocusEdge);
		}

		RECT rcArt;
		rcArt.left = rcCell.left + k_padX;
		rcArt.top = rcCell.top + k_padY;
		rcArt.right = rcArt.left + lo.artSize;
		rcArt.bottom = rcArt.top + lo.artSize;

		ensureThumb(a, lo.artSize);
		if (a.thumb.valid()) {
			if (m_thumbDC == nullptr) m_thumbDC = CreateCompatibleDC(nullptr);
			if (m_thumbDC != nullptr) {
				HGDIOBJ old = SelectObject(m_thumbDC, a.thumb.handle);
				const int x = rcArt.left + (lo.artSize - a.thumb.width) / 2;
				const int y = rcArt.bottom - a.thumb.height;
				BitBlt(dc, x, y, a.thumb.width, a.thumb.height, m_thumbDC, 0, 0, SRCCOPY);
				SelectObject(m_thumbDC, old);
			}
		} else {
			drawPlaceholder(dc, rcArt);
		}

		int lines = 0;
		if (m_config.showTitle) ++lines;
		if (m_config.showArtist) ++lines;
		if (m_config.showDate) ++lines;
		if (lines == 0) return;

		int y = rcArt.bottom + k_textGap;
		const UINT fmt = DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;

		auto line = [&](const std::wstring& text, bool bold, COLORREF color) {
			RECT rcText = { rcArt.left, y, rcArt.right, y + m_lineH };
			y += m_lineH;
			if (text.empty()) return;
			HGDIOBJ old = SelectObject(dc, bold ? m_fontBold : m_fontNormal);
			SetTextColor(dc, color);
			DrawTextW(dc, text.c_str(), (int)text.size(), &rcText, fmt);
			SelectObject(dc, old);
		};

		if (m_config.showTitle) line(a.wTitle, true, m_clrText);
		if (m_config.showArtist) line(a.wArtist, false, m_clrDim);
		if (m_config.showDate) line(a.wDate, false, m_clrDim);
	}

	void grid_window::drawPlaceholder(HDC dc, const RECT& rcArt) {
		const int size = rcArt.right - rcArt.left;

		FillRect(dc, &rcArt, m_brPlaceholder);
		FrameRect(dc, &rcArt, m_brPlaceholderEdge);

		const int wanted = std::max(12, size / 2);
		if (m_fontGlyph == nullptr || m_glyphSize != wanted) {
			if (m_fontGlyph != nullptr) DeleteObject(m_fontGlyph);
			LOGFONTW lf = {};
			lf.lfHeight = -wanted;
			lf.lfWeight = FW_NORMAL;
			lf.lfCharSet = DEFAULT_CHARSET;
			lf.lfQuality = CLEARTYPE_QUALITY;
			lstrcpynW(lf.lfFaceName, L"Segoe UI Symbol", LF_FACESIZE);
			m_fontGlyph = CreateFontIndirectW(&lf);
			m_glyphSize = wanted;
		}

		if (m_fontGlyph != nullptr) {
			HGDIOBJ old = SelectObject(dc, m_fontGlyph);
			SetTextColor(dc, blend(m_clrText, m_clrBack, 28));
			RECT rc = rcArt;
			DrawTextW(dc, L"\x266B", 1, &rc,
				DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
			SelectObject(dc, old);
		}
	}

	void grid_window::drawStatusText(HDC dc, const RECT& rcClient, const layout_t& lo) {
		const char* text;
		if (m_loading) {
			text = "Loading album list\xE2\x80\xA6";
		} else if (!m_albums.empty()) {
			text = "No albums match the filter.";
		} else {
			bool haveLibrary = false;
			auto api = library_manager::tryGet();
			if (api.is_valid()) haveLibrary = api->is_library_enabled();
			text = haveLibrary
				? "No albums found in the Media Library."
				: "The Media Library is empty.\nAdd your music folders in Preferences > Media Library.";
		}

		HGDIOBJ old = SelectObject(dc, m_fontNormal);
		SetTextColor(dc, m_clrDim);
		RECT rc = { rcClient.left, lo.gridTop, lo.gridRight, lo.splitTop };
		const std::wstring w = widen(text);
		DrawTextW(dc, w.c_str(), (int)w.size(), &rc,
			DT_CENTER | DT_VCENTER | DT_NOPREFIX | DT_WORDBREAK);
		SelectObject(dc, old);
	}

	// =====================================================================
	// Details drawer
	// =====================================================================

	int grid_window::drawerRowHeight() const {
		return m_lineH + MulDiv(5, m_dpi, 96);
	}

	RECT grid_window::drawerCoverRect(const layout_t& lo) const {
		const int pad = MulDiv(k_drawerPad, m_dpi, 96);
		const int top = lo.drawerTop + pad;
		const int bottom = std::max(top, lo.clientH - pad);
		int size = bottom - top;
		const int maxSize = MulDiv(k_drawerCoverMax, m_dpi, 96);
		if (size > maxSize) size = maxSize;
		if (size < 1) size = 1;
		RECT rc = { pad, top, pad + size, top + size };
		return rc;
	}

	RECT grid_window::drawerInfoRect(const layout_t& lo) const {
		const int pad = MulDiv(k_drawerPad, m_dpi, 96);
		const RECT rcCover = drawerCoverRect(lo);
		RECT rc;
		rc.left = rcCover.right + pad;
		rc.top = rcCover.top;
		rc.right = rc.left + MulDiv(k_drawerInfoW, m_dpi, 96);
		rc.bottom = std::max(rc.top, (LONG)(lo.clientH - pad));
		return rc;
	}

	RECT grid_window::drawerListRect(const layout_t& lo) const {
		const int pad = MulDiv(k_drawerPad, m_dpi, 96);
		const RECT rcInfo = drawerInfoRect(lo);
		RECT rc;
		rc.left = rcInfo.right + pad;
		rc.top = lo.drawerTop + pad;
		rc.right = lo.gridRight;
		rc.bottom = std::max(rc.top, (LONG)(lo.clientH - pad));
		if (rc.right < rc.left) rc.right = rc.left;
		return rc;
	}

	void grid_window::ensureTrackScripts() {
		if (m_tfTrackTitle.is_valid()) return;
		auto compiler = titleformat_compiler::tryGet();
		if (compiler.is_empty()) return;
		compiler->compile_safe_ex(m_tfTrackNum, "$if2(%tracknumber%,)", "");
		compiler->compile_safe_ex(m_tfTrackTitle, "$if2(%title%,%filename%)", "");
	}

	//! Forgets whatever the drawer was showing. Called whenever album indices
	//! stop meaning what they meant - a refresh, or a re-sort.
	void grid_window::resetDrawer() {
		m_drawerFor = SIZE_MAX;
		m_drawerTitleW.clear();
		m_drawerInfoW.clear();
		m_drawerRows.clear();
		m_drawerScroll = 0;
		m_drawerSel = SIZE_MAX;
		m_drawerHover = SIZE_MAX;
		m_drawerCover.reset();
		m_drawerCoverBox = 0;
		m_drawerImage.release();
		m_drawerImageOp.release();
		++m_drawerGeneration;
	}

	//! Rebuilds the drawer's contents when the focused tile changes. Cheap and
	//! idempotent, so it is safe to call from the paint path.
	void grid_window::updateDrawer() {
		const size_t real = (m_focus < m_view.size()) ? m_view[m_focus] : SIZE_MAX;
		if (real == m_drawerFor) return;

		resetDrawer();
		m_drawerFor = real;

		if (real == SIZE_MAX || real >= m_albums.size()) {
			updateDrawerScrollBar();
			return;
		}

		const album_t& a = m_albums[real];
		m_drawerTitleW = a.wTitle;
		if (!a.wArtist.empty()) m_drawerInfoW.push_back(a.wArtist);

		{
			const size_t n = a.tracks.get_count();
			pfc::string8 line;
			line << n << (n == 1 ? " track" : " tracks");
			if (!a.date.is_empty()) line << "   \xC2\xB7   " << a.date;
			const pfc::string8 total = formatDuration(a.lengthSeconds);
			if (!total.is_empty()) line << "   \xC2\xB7   " << total;
			m_drawerInfoW.push_back(widen(line));
		}
		if (!a.genre.is_empty()) m_drawerInfoW.push_back(widen(a.genre));

		ensureTrackScripts();
		pfc::string8 tmp;
		m_drawerRows.reserve(a.tracks.get_count());
		for (size_t i = 0; i < a.tracks.get_count(); ++i) {
			metadb_handle_ptr handle = a.tracks[i];
			track_row_t row;
			if (handle.is_valid()) {
				if (m_tfTrackNum.is_valid()) {
					tmp.reset();
					handle->format_title(nullptr, tmp, m_tfTrackNum, nullptr);
					row.num = widen(tmp);
				}
				if (row.num.empty()) {
					pfc::string8 n; n << (i + 1);
					row.num = widen(n);
				}
				if (m_tfTrackTitle.is_valid()) {
					tmp.reset();
					handle->format_title(nullptr, tmp, m_tfTrackTitle, nullptr);
					row.title = widen(tmp);
				}
				row.dur = widen(formatDuration(handle->get_length()));
			}
			m_drawerRows.push_back(std::move(row));
		}

		updateDrawerScrollBar();
		// A crisper cover than the grid thumbnail, once the user settles.
		if (m_hwnd != nullptr) SetTimer(m_hwnd, TIMER_DRAWER, 120, nullptr);
	}

	void grid_window::updateDrawerScrollBar() {
		if (m_hwnd == nullptr || m_sbTracks == nullptr) return;
		const layout_t lo = computeLayout();
		const RECT rcList = drawerListRect(lo);
		const int listH = std::max(0, (int)(rcList.bottom - rcList.top));
		const int total = (int)m_drawerRows.size() * drawerRowHeight();

		const int maxScroll = std::max(0, total - listH);
		if (m_drawerScroll > maxScroll) m_drawerScroll = maxScroll;
		if (m_drawerScroll < 0) m_drawerScroll = 0;

		SCROLLINFO si = { sizeof(si) };
		si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
		si.nMin = 0;
		si.nMax = total > 0 ? total - 1 : 0;
		si.nPage = listH > 0 ? (UINT)listH : 1;
		si.nPos = m_drawerScroll;
		SetScrollInfo(m_sbTracks, SB_CTL, &si, TRUE);
	}

	void grid_window::setDrawerScroll(int pos) {
		const layout_t lo = computeLayout();
		const RECT rcList = drawerListRect(lo);
		const int listH = std::max(0, (int)(rcList.bottom - rcList.top));
		const int total = (int)m_drawerRows.size() * drawerRowHeight();
		const int maxScroll = std::max(0, total - listH);
		if (pos < 0) pos = 0;
		if (pos > maxScroll) pos = maxScroll;
		if (pos == m_drawerScroll) return;
		m_drawerScroll = pos;

		if (m_sbTracks != nullptr) {
			SCROLLINFO si = { sizeof(si) };
			si.fMask = SIF_POS;
			si.nPos = m_drawerScroll;
			SetScrollInfo(m_sbTracks, SB_CTL, &si, TRUE);
		}
		invalidateDrawer();
	}

	size_t grid_window::drawerHitTest(const layout_t& lo, POINT pt) const {
		if (!lo.haveDrawer || m_drawerRows.empty()) return SIZE_MAX;
		const RECT rcList = drawerListRect(lo);
		if (pt.x < rcList.left || pt.x >= rcList.right) return SIZE_MAX;
		if (pt.y < rcList.top || pt.y >= rcList.bottom) return SIZE_MAX;
		const int rowH = drawerRowHeight();
		if (rowH < 1) return SIZE_MAX;
		const size_t row = (size_t)((pt.y - rcList.top + m_drawerScroll) / rowH);
		if (row >= m_drawerRows.size()) return SIZE_MAX;
		return row;
	}

	void grid_window::requestDrawerCover() {
		if (m_hwnd == nullptr) return;
		if (m_drawerFor == SIZE_MAX || m_drawerFor >= m_albums.size()) return;

		const layout_t lo = computeLayout();
		if (!lo.haveDrawer) return;
		const RECT rcCover = drawerCoverRect(lo);
		const uint32_t want = (uint32_t)std::max<LONG>(32, rcCover.right - rcCover.left);

		auto loader = fb2k::imageLoader::tryGet();
		if (loader.is_empty()) return;

		album_t& a = m_albums[m_drawerFor];
		if (a.tracks.get_count() == 0) return;
		fb2k::imageLocation_t loc;
		if (!loc.setTrack2(a.tracks[0], album_art_ids::cover_front)) return;

		fb2k::imageLoader::arg_t arg(fb2k::imageSizeMake(want, want));

		fb2k::imageRef cached;
		try {
			cached = loader->tryLoadFromCache(loc, arg);
		} catch (...) {}
		if (cached.is_valid()) {
			m_drawerImage = cached;
			m_drawerCover.reset();
			m_drawerCoverBox = 0;
			invalidateDrawer();
			return;
		}

		auto alive = m_alive;
		grid_window* self = this;
		const uint64_t generation = m_drawerGeneration;
		try {
			m_drawerImageOp = loader->beginLoad(loc, arg,
				fb2k::makeObjReceiver([alive, self, generation](fb2k::objRef obj) {
					if (!*alive) return;
					if (core_api::is_main_thread()) {
						self->onDrawerCoverLoaded(generation, obj);
					} else {
						fb2k::inMainThread([alive, self, generation, obj]() {
							if (!*alive) return;
							self->onDrawerCoverLoaded(generation, obj);
						});
					}
				}));
		} catch (...) {}
	}

	void grid_window::onDrawerCoverLoaded(uint64_t generation, fb2k::objRef obj) {
		if (generation != m_drawerGeneration) return;
		m_drawerImageOp.release();

		fb2k::imageRef img;
		if (obj.is_valid()) obj->cast(img);
		if (img.is_empty()) return;

		m_drawerImage = img;
		m_drawerCover.reset();
		m_drawerCoverBox = 0;
		invalidateDrawer();
	}

	void grid_window::ensureDrawerCover(int box) {
		if (box < 1) return;
		if (m_drawerCover.valid() && m_drawerCoverBox == box) return;
		if (m_drawerFor == SIZE_MAX || m_drawerFor >= m_albums.size()) return;

		// Prefer the dedicated drawer-resolution load; fall back to the grid
		// thumbnail's source so something shows up immediately.
		fb2k::imageRef source = m_drawerImage;
		if (source.is_empty()) source = m_albums[m_drawerFor].image;
		if (source.is_empty()) return;

		if (renderCover(source, box, m_drawerCover)) m_drawerCoverBox = box;
	}

	void grid_window::drawDrawer(HDC dc, const layout_t& lo) {
		// Splitter, then the drawer body.
		RECT rcSplit = { 0, lo.splitTop, lo.clientW, lo.drawerTop };
		FillRect(dc, &rcSplit, m_brHeader);
		RECT rcTopLine = { 0, lo.splitTop, lo.clientW, lo.splitTop + 1 };
		FillRect(dc, &rcTopLine, m_brLine);

		RECT rcBody = { 0, lo.drawerTop, lo.clientW, lo.clientH };
		FillRect(dc, &rcBody, m_brHeader);

		HGDIOBJ oldFont = SelectObject(dc, m_fontNormal);

		if (m_drawerFor == SIZE_MAX || m_drawerFor >= m_albums.size()) {
			SetTextColor(dc, m_clrDim);
			RECT rc = rcBody;
			DrawTextW(dc, L"Select an album to see its details and tracks.", -1, &rc,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
			SelectObject(dc, oldFont);
			return;
		}

		// Cover.
		const RECT rcCover = drawerCoverRect(lo);
		const int box = (int)(rcCover.right - rcCover.left);
		ensureDrawerCover(box);
		if (m_drawerCover.valid()) {
			if (m_thumbDC == nullptr) m_thumbDC = CreateCompatibleDC(nullptr);
			if (m_thumbDC != nullptr) {
				HGDIOBJ old = SelectObject(m_thumbDC, m_drawerCover.handle);
				const int x = rcCover.left + (box - m_drawerCover.width) / 2;
				const int y = rcCover.top + (box - m_drawerCover.height) / 2;
				BitBlt(dc, x, y, m_drawerCover.width, m_drawerCover.height, m_thumbDC, 0, 0, SRCCOPY);
				SelectObject(m_thumbDC, old);
			}
		} else {
			drawPlaceholder(dc, rcCover);
		}

		// Title and info lines.
		const RECT rcInfo = drawerInfoRect(lo);
		int y = rcInfo.top;
		const int lineH = m_lineH + MulDiv(2, m_dpi, 96);
		const UINT infoFmt = DT_SINGLELINE | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS | DT_VCENTER;

		if (!m_drawerTitleW.empty() && y + lineH <= rcInfo.bottom) {
			SelectObject(dc, m_fontBold);
			SetTextColor(dc, m_clrText);
			RECT rc = { rcInfo.left, y, rcInfo.right, y + lineH };
			DrawTextW(dc, m_drawerTitleW.c_str(), (int)m_drawerTitleW.size(), &rc, infoFmt);
			SelectObject(dc, m_fontNormal);
			y += lineH;
		}
		for (const std::wstring& line : m_drawerInfoW) {
			if (y + lineH > rcInfo.bottom) break;
			SetTextColor(dc, m_clrDim);
			RECT rc = { rcInfo.left, y, rcInfo.right, y + lineH };
			DrawTextW(dc, line.c_str(), (int)line.size(), &rc, infoFmt);
			y += lineH;
		}

		// Track list.
		const RECT rcList = drawerListRect(lo);
		if (rcList.right <= rcList.left || rcList.bottom <= rcList.top) {
			SelectObject(dc, oldFont);
			return;
		}

		HRGN listClip = CreateRectRgn(rcList.left, rcList.top, rcList.right, rcList.bottom);
		SelectClipRgn(dc, listClip);

		const int rowH = drawerRowHeight();
		const int numW = MulDiv(k_trackNumW, m_dpi, 96);
		const int durW = MulDiv(k_trackDurW, m_dpi, 96);
		const int gap = MulDiv(k_trackGap, m_dpi, 96);

		int firstRow = m_drawerScroll / rowH;
		if (firstRow < 0) firstRow = 0;
		const int listH = (int)(rcList.bottom - rcList.top);
		int lastRow = (m_drawerScroll + listH) / rowH;
		if (lastRow > (int)m_drawerRows.size() - 1) lastRow = (int)m_drawerRows.size() - 1;

		for (int r = firstRow; r <= lastRow; ++r) {
			const track_row_t& row = m_drawerRows[(size_t)r];
			RECT rcRow;
			rcRow.left = rcList.left;
			rcRow.right = rcList.right;
			rcRow.top = rcList.top + r * rowH - m_drawerScroll;
			rcRow.bottom = rcRow.top + rowH;

			const bool selected = ((size_t)r == m_drawerSel);
			const bool hovered = ((size_t)r == m_drawerHover);
			if (selected) FillRect(dc, &rcRow, hovered ? m_brSelHot : m_brSel);
			else if (hovered) FillRect(dc, &rcRow, m_brHot);

			RECT rcNum = { rcRow.left, rcRow.top, rcRow.left + numW, rcRow.bottom };
			SetTextColor(dc, m_clrDim);
			if (!row.num.empty()) {
				DrawTextW(dc, row.num.c_str(), (int)row.num.size(), &rcNum,
					DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
			}

			RECT rcDur = { rcRow.right - durW, rcRow.top, rcRow.right, rcRow.bottom };
			if (!row.dur.empty()) {
				DrawTextW(dc, row.dur.c_str(), (int)row.dur.size(), &rcDur,
					DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
			}

			RECT rcTitle = { rcNum.right + gap, rcRow.top, rcDur.left - gap, rcRow.bottom };
			if (rcTitle.right > rcTitle.left && !row.title.empty()) {
				SetTextColor(dc, m_clrText);
				DrawTextW(dc, row.title.c_str(), (int)row.title.size(), &rcTitle,
					DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
			}
		}

		SelectClipRgn(dc, nullptr);
		DeleteObject(listClip);
		SelectObject(dc, oldFont);
	}

	void grid_window::playDrawerTrack(size_t row) {
		if (m_drawerFor == SIZE_MAX || m_drawerFor >= m_albums.size()) return;
		const album_t& a = m_albums[m_drawerFor];
		if (row >= a.tracks.get_count()) return;

		auto api = playlist_manager::tryGet();
		if (api.is_empty()) return;

		const pfc::string8 name = readTargetPlaylistName();
		const size_t playlist = api->find_or_create_playlist_unlocked(name, name.length());
		if (playlist == SIZE_MAX) return;

		api->playlist_clear(playlist);
		api->playlist_add_items(playlist, a.tracks, pfc::bit_array_false());
		api->set_active_playlist(playlist);
		api->playlist_set_focus_item(playlist, row);
		if (!api->playlist_execute_default_action(playlist, row)) {
			auto pb = playback_control::tryGet();
			if (pb.is_valid()) pb->start(playback_control::track_command_play);
		}

		m_drawerSel = row;
		invalidateDrawer();
	}

	void grid_window::showTrackContextMenu(POINT ptScreen, metadb_handle_list_cref tracks) {
		if (tracks.get_count() == 0) return;

		HMENU menu = CreatePopupMenu();
		if (menu == nullptr) return;

		AppendMenuW(menu, MF_STRING, IDC_PLAY, L"Play");
		SetMenuDefaultItem(menu, IDC_PLAY, FALSE);
		AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

		contextmenu_manager::ptr cm;
		try {
			cm = contextmenu_manager::g_create();
			cm->init_context(tracks, contextmenu_manager::flag_show_shortcuts);
			cm->win32_build_menu(menu, IDC_CM_BASE, IDC_CM_COUNT);
		} catch (...) {
			cm.release();
		}

		const int cmd = (int)TrackPopupMenuEx(menu,
			TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
			ptScreen.x, ptScreen.y, m_hwnd, nullptr);
		DestroyMenu(menu);

		if (cmd == 0) return;
		if (cmd >= IDC_CM_BASE) {
			if (cm.is_valid()) cm->execute_by_id((unsigned)(cmd - IDC_CM_BASE));
			return;
		}
		if (cmd == IDC_PLAY && m_drawerSel != SIZE_MAX) playDrawerTrack(m_drawerSel);
	}

	// =====================================================================
	// Album list
	// =====================================================================

	void grid_window::requestRefresh(bool immediate) {
		if (m_hwnd == nullptr) return;
		if (immediate) {
			KillTimer(m_hwnd, TIMER_REFRESH);
			doRefresh();
		} else {
			// Coalesce bursts of library notifications.
			SetTimer(m_hwnd, TIMER_REFRESH, 600, nullptr);
		}
	}

	void grid_window::doRefresh() {
		m_patterns = readPatterns();
		const scripts_t scripts = compileScripts(m_patterns, m_config);

		metadb_handle_list all;
		auto api = library_manager::tryGet();
		if (api.is_valid()) {
			try {
				api->get_all_items(all);
			} catch (...) {}
		}

		// At startup the Media Library may not have finished loading yet. Poll
		// until it has; after that the library callbacks keep us up to date.
		bool libraryReady = true;
		{
			auto v4 = library_manager_v4::tryGet();
			if (v4.is_valid()) libraryReady = v4->is_initialized();
		}
		if (!libraryReady) {
			m_libraryWaiting = true;
			SetTimer(m_hwnd, TIMER_REFRESH, 750, nullptr);
		} else {
			m_libraryWaiting = false;
		}

		const uint64_t generation = ++m_generation;
		m_loading = true;

		auto alive = m_alive;
		grid_window* self = this;
		buildAlbums(all, scripts, [alive, self, generation](albums_ptr albums) {
			if (!*alive) return;
			self->applyAlbums(albums, generation);
		});

		if (m_view.empty()) {
			m_bufferDirty = true;
			InvalidateRect(m_hwnd, nullptr, FALSE);
		}
	}

	void grid_window::applyAlbums(albums_ptr albums, uint64_t generation) {
		if (generation != m_generation) return;   // superseded by a newer refresh
		m_loading = false;

		// Try to keep the focused tile under the cursor across refreshes.
		pfc::string8 focusKey;
		if (m_focus < m_view.size()) {
			const album_t& a = at(m_focus);
			focusKey = a.title;
			focusKey << "\x01" << a.artist;
		}

		++m_artGeneration;        // indices into the old list are meaningless now
		m_artOrder.clear();
		resetDrawer();
		m_albums = std::move(*albums);
		m_view.clear();

		rebuildView(false);

		if (!focusKey.is_empty()) {
			for (size_t i = 0; i < m_albums.size(); ++i) {
				pfc::string8 k = m_albums[i].title;
				k << "\x01" << m_albums[i].artist;
				if (strcmp(k, focusKey) == 0) {
					const size_t v = m_albums[i].viewPos;
					if (v != SIZE_MAX && v < m_selected.size()) {
						m_focus = v;
						m_anchor = v;
						m_selected[v] = true;
						ensureVisible(v);
					}
					break;
				}
			}
		}

		m_bufferDirty = true;
		InvalidateRect(m_hwnd, nullptr, FALSE);
	}

	void grid_window::dropThumbs() {
		for (album_t& a : m_albums) {
			a.thumb.reset();
			a.thumbBox = 0;
		}
		// The drawer cover has the panel background baked into it too.
		m_drawerCover.reset();
		m_drawerCoverBox = 0;
	}

	void grid_window::dropArtwork() {
		++m_artGeneration;   // invalidate loads that are still in flight
		for (album_t& a : m_albums) {
			a.image.release();
			a.loadOp.release();
			a.thumb.reset();
			a.thumbBox = 0;
			a.artRequested = false;
			a.artMissing = false;
			a.artSize = 0;
		}
		m_artOrder.clear();
	}

	void grid_window::noteArtLive(size_t index, int artSize) {
		// Budget roughly 160 MB of decoded thumbnails.
		const double perImage = std::max(1.0, (double)artSize * (double)artSize * 4.0);
		size_t budget = (size_t)(160.0 * 1024.0 * 1024.0 / perImage);
		if (budget < 64) budget = 64;
		if (budget > 8192) budget = 8192;
		m_artBudget = budget;

		m_artOrder.push_back(index);
	}

	void grid_window::trimArtCache(size_t firstVisible, size_t lastVisible) {
		if (m_artOrder.size() <= m_artBudget) return;

		size_t toDrop = m_artOrder.size() - m_artBudget;
		std::vector<size_t> kept;
		kept.reserve(m_artOrder.size());

		for (size_t n = 0; n < m_artOrder.size(); ++n) {
			const size_t index = m_artOrder[n];
			if (index >= m_albums.size()) continue;        // stale entry, forget it
			album_t& a = m_albums[index];
			const size_t vp = a.viewPos;
			const bool onScreen = (vp != SIZE_MAX && vp >= firstVisible && vp <= lastVisible);
			if (toDrop > 0 && !onScreen && !a.artRequested) {
				a.image.release();
				a.thumb.reset();
				a.thumbBox = 0;
				a.artSize = 0;
				a.artMissing = false;
				--toDrop;
				continue;
			}
			kept.push_back(index);
		}
		m_artOrder.swap(kept);
	}

	void grid_window::requestVisibleArt() {
		if (m_hwnd == nullptr || m_view.empty()) return;
		const layout_t lo = computeLayout();
		size_t first = 1, last = 0;
		visibleRange(lo, first, last);
		requestArt(lo, first, last);
	}

	void grid_window::requestArt(const layout_t& lo, size_t first, size_t last) {
		auto loader = fb2k::imageLoader::tryGet();
		if (loader.is_empty()) return;

		const uint32_t wantSize = (uint32_t)lo.artSize;
		fb2k::imageLoader::arg_t arg(fb2k::imageSizeMake(wantSize, wantSize));

		for (size_t v = first; v <= last && v < m_view.size(); ++v) {
			const size_t index = m_view[v];
			album_t& a = m_albums[index];
			if (a.image.is_valid() && a.artSize >= wantSize) continue;
			if (a.artRequested) continue;
			if (a.artMissing && a.artSize >= wantSize) continue;
			if (a.tracks.get_count() == 0) continue;

			fb2k::imageLocation_t loc;
			if (!loc.setTrack2(a.tracks[0], album_art_ids::cover_front)) continue;

			// Already decoded and cached by the core? Take it right away.
			fb2k::imageRef cached;
			try {
				cached = loader->tryLoadFromCache(loc, arg);
			} catch (...) {}
			if (cached.is_valid()) {
				a.image = cached;
				a.artSize = wantSize;
				a.artMissing = false;
				a.thumb.reset();
				a.thumbBox = 0;
				noteArtLive(index, lo.artSize);
				continue;
			}

			if (m_scrollBusy) continue;   // do not flood the loader mid-fling

			a.artSize = wantSize;

			auto alive = m_alive;
			grid_window* self = this;
			const uint64_t generation = m_artGeneration;
			a.artRequested = true;
			try {
				a.loadOp = loader->beginLoad(loc, arg,
					fb2k::makeObjReceiver([alive, self, index, generation, wantSize](fb2k::objRef obj) {
						if (!*alive) return;
						if (core_api::is_main_thread()) {
							self->onArtLoaded(index, generation, wantSize, obj);
						} else {
							fb2k::inMainThread([alive, self, index, generation, wantSize, obj]() {
								if (!*alive) return;
								self->onArtLoaded(index, generation, wantSize, obj);
							});
						}
					}));
			} catch (...) {
				a.artRequested = false;
				a.artMissing = true;
			}
		}

		trimArtCache(first, last);
	}

	void grid_window::onArtLoaded(size_t index, uint64_t generation, uint32_t size, fb2k::objRef obj) {
		if (generation != m_artGeneration) return;
		if (index >= m_albums.size()) return;

		album_t& a = m_albums[index];
		a.artRequested = false;
		a.loadOp.release();

		fb2k::imageRef img;
		if (obj.is_valid()) obj->cast(img);

		if (img.is_valid()) {
			a.image = img;
			a.artSize = size;
			a.artMissing = false;
			a.thumb.reset();
			a.thumbBox = 0;
			noteArtLive(index, (int)size);
		} else {
			a.artMissing = true;
			a.artSize = size;
		}

		// Repaint just this tile; a library full of covers arriving one by one
		// would otherwise repaint the whole panel hundreds of times.
		invalidateCell(a.viewPos);
	}

	// =====================================================================
	// Selection and interaction
	// =====================================================================

	void grid_window::onLButtonDown(POINT pt, UINT flags) {
		const layout_t lo = computeLayout();
		if (lo.gridTop > 0 && pt.y < lo.gridTop) {
			RECT rcLabel, rcEdit, rcSort, rcCount;
			headerLayout(lo, rcLabel, rcEdit, rcSort, rcCount);
			if (PtInRect(&rcSort, pt)) {
				showSortMenu();
				return;
			}
			if (PtInRect(&rcEdit, pt) && m_edit != nullptr) {
				SetFocus(m_edit);
				return;
			}
			return;
		}

		if (lo.haveDrawer && pt.y >= lo.splitTop) {
			if (pt.y < lo.drawerTop) {
				// On the splitter: start resizing the drawer.
				SetFocus(m_hwnd);
				m_dragSplitter = true;
				m_dragStartY = pt.y;
				m_dragStartHeight = lo.clientH - lo.drawerTop;
				SetCapture(m_hwnd);
				return;
			}
			SetFocus(m_hwnd);
			const size_t row = drawerHitTest(lo, pt);
			if (row != m_drawerSel) {
				m_drawerSel = row;
				invalidateDrawer();
			}
			return;
		}

		SetFocus(m_hwnd);
		const size_t hit = hitTest(pt);
		if (hit == SIZE_MAX) {
			if ((flags & (MK_CONTROL | MK_SHIFT)) == 0) {
				m_selected.assign(m_view.size(), false);
				m_bufferDirty = true;
				InvalidateRect(m_hwnd, nullptr, FALSE);
			}
			return;
		}
		select(hit, (flags & MK_SHIFT) != 0, (flags & MK_CONTROL) != 0);
	}

	void grid_window::onRButtonUp(POINT pt) {
		const layout_t lo = computeLayout();
		if (lo.gridTop > 0 && pt.y < lo.gridTop) return;

		// Inside the drawer, offer the standard menu for the clicked track.
		if (lo.haveDrawer && pt.y >= lo.drawerTop) {
			SetFocus(m_hwnd);
			const size_t row = drawerHitTest(lo, pt);
			if (row == SIZE_MAX) return;
			if (row != m_drawerSel) {
				m_drawerSel = row;
				invalidateDrawer();
			}
			if (m_drawerFor >= m_albums.size()) return;
			const album_t& a = m_albums[m_drawerFor];
			if (row >= a.tracks.get_count()) return;
			metadb_handle_list one;
			one.add_item(a.tracks[row]);
			POINT screen = pt;
			ClientToScreen(m_hwnd, &screen);
			showTrackContextMenu(screen, one);
			return;
		}
		if (lo.haveDrawer && pt.y >= lo.splitTop) return;   // the splitter

		SetFocus(m_hwnd);
		const size_t hit = hitTest(pt);
		if (hit != SIZE_MAX) {
			const bool alreadySelected = hit < m_selected.size() && m_selected[hit];
			if (!alreadySelected) select(hit, false, false);
			else {
				const size_t previous = m_focus;
				m_focus = hit;
				invalidateCell(previous);
				invalidateCell(hit);
			}
		}
		POINT screen = pt;
		ClientToScreen(m_hwnd, &screen);
		showContextMenu(screen);
	}

	void grid_window::select(size_t viewIndex, bool shift, bool ctrl) {
		if (viewIndex >= m_view.size()) return;
		if (m_selected.size() != m_view.size()) m_selected.assign(m_view.size(), false);

		if (shift && m_anchor < m_view.size()) {
			m_selected.assign(m_view.size(), false);
			size_t a = std::min(m_anchor, viewIndex), b = std::max(m_anchor, viewIndex);
			for (size_t i = a; i <= b; ++i) m_selected[i] = true;
			m_focus = viewIndex;
			invalidateDrawer();
			ensureVisible(viewIndex);
			m_bufferDirty = true;
			InvalidateRect(m_hwnd, nullptr, FALSE);
			return;
		}

		const size_t previousFocus = m_focus;
		if (ctrl) {
			m_selected[viewIndex] = !m_selected[viewIndex];
			m_anchor = viewIndex;
			m_focus = viewIndex;
			invalidateDrawer();
			ensureVisible(viewIndex);
			invalidateCell(previousFocus);
			invalidateCell(viewIndex);
			return;
		}

		// Plain click: only the old selection and the new one change.
		std::vector<size_t> wasSelected;
		for (size_t i = 0; i < m_selected.size(); ++i) if (m_selected[i]) wasSelected.push_back(i);
		m_selected.assign(m_view.size(), false);
		m_selected[viewIndex] = true;
		m_anchor = viewIndex;
		m_focus = viewIndex;
		invalidateDrawer();
		ensureVisible(viewIndex);
		for (size_t i : wasSelected) invalidateCell(i);
		invalidateCell(previousFocus);
		invalidateCell(viewIndex);
	}

	void grid_window::selectAll() {
		m_selected.assign(m_view.size(), true);
		m_bufferDirty = true;
		InvalidateRect(m_hwnd, nullptr, FALSE);
	}

	void grid_window::moveFocus(int delta, bool shift, bool ctrl) {
		if (m_view.empty()) return;
		size_t next;
		if (m_focus == SIZE_MAX) {
			next = delta > 0 ? 0 : m_view.size() - 1;
		} else {
			const long long candidate = (long long)m_focus + delta;
			if (candidate < 0) next = 0;
			else if (candidate >= (long long)m_view.size()) next = m_view.size() - 1;
			else next = (size_t)candidate;
		}
		if (ctrl) {
			const size_t previous = m_focus;
			m_focus = next;
			invalidateDrawer();
			ensureVisible(next);
			invalidateCell(previous);
			invalidateCell(next);
		} else {
			select(next, shift, false);
		}
	}

	void grid_window::onKeyDown(UINT key) {
		const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
		const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const layout_t lo = computeLayout();
		const int perPage = std::max(1, lo.gridH / std::max(1, lo.cellH)) * lo.columns;

		switch (key) {
		case VK_LEFT:  moveFocus(-1, shift, ctrl); break;
		case VK_RIGHT: moveFocus(1, shift, ctrl); break;
		case VK_UP:    moveFocus(-lo.columns, shift, ctrl); break;
		case VK_DOWN:  moveFocus(lo.columns, shift, ctrl); break;
		case VK_PRIOR: moveFocus(-perPage, shift, ctrl); break;
		case VK_NEXT:  moveFocus(perPage, shift, ctrl); break;
		case VK_HOME:  if (!m_view.empty()) select(0, shift, false); break;
		case VK_END:   if (!m_view.empty()) select(m_view.size() - 1, shift, false); break;
		case VK_RETURN: playSelection(); break;
		case VK_F5:    requestRefresh(true); break;
		case VK_TAB:
			if (m_edit != nullptr) SetFocus(m_edit);
			break;
		case VK_ESCAPE:
			if (m_edit != nullptr && GetWindowTextLengthW(m_edit) > 0) SetWindowTextW(m_edit, L"");
			break;
		case VK_SPACE:
			if (m_focus != SIZE_MAX && ctrl) select(m_focus, false, true);
			break;
		case 'A':
			if (ctrl) selectAll();
			break;
		case 'F':
			if (ctrl && m_edit != nullptr) {
				SetFocus(m_edit);
				SendMessageW(m_edit, EM_SETSEL, 0, -1);
			}
			break;
		case 'D':
			if (ctrl) {
				config_t cfg = m_config;
				cfg.showDrawer = !cfg.showDrawer;
				setConfigAndRelayout(cfg, false);
			}
			break;
		default:
			break;
		}
	}

	void grid_window::onChar(wchar_t ch) {
		if (ch < 0x20) return;
		if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) return;
		const DWORD now = GetTickCount();
		if (now - m_findTick > 1200) m_findText.clear();
		m_findTick = now;
		m_findText.push_back(ch);
		SetTimer(m_hwnd, TIMER_FIND, 1500, nullptr);
		typeToFind(m_findText.c_str());
	}

	void grid_window::typeToFind(const wchar_t* text) {
		if (text == nullptr || *text == 0 || m_view.empty()) return;

		// Convert the typed prefix to lowercase UTF-8 and match against titles.
		std::wstring lower(text);
		std::transform(lower.begin(), lower.end(), lower.begin(),
			[](wchar_t c) { return (wchar_t)towlower(c); });

		const int need = WideCharToMultiByte(CP_UTF8, 0, lower.c_str(), (int)lower.size(), nullptr, 0, nullptr, nullptr);
		if (need <= 0) return;
		std::string prefix((size_t)need, '\0');
		WideCharToMultiByte(CP_UTF8, 0, lower.c_str(), (int)lower.size(), &prefix[0], need, nullptr, nullptr);

		const size_t start = (m_focus == SIZE_MAX) ? 0 : m_focus;
		for (size_t n = 0; n < m_view.size(); ++n) {
			const size_t i = (start + n) % m_view.size();
			const char* key = at(i).searchKey;
			if (key != nullptr && strncmp(key, prefix.c_str(), prefix.size()) == 0) {
				select(i, false, false);
				return;
			}
		}
	}

	metadb_handle_list grid_window::selectedTracks() const {
		metadb_handle_list out;
		for (size_t i = 0; i < m_view.size(); ++i) {
			if (i < m_selected.size() && m_selected[i]) out.add_items(at(i).tracks);
		}
		if (out.get_count() == 0 && m_focus < m_view.size()) {
			out.add_items(at(m_focus).tracks);
		}
		return out;
	}

	void grid_window::playSelection() {
		metadb_handle_list tracks = selectedTracks();
		if (tracks.get_count() == 0) return;

		auto api = playlist_manager::tryGet();
		if (api.is_empty()) return;

		const pfc::string8 name = readTargetPlaylistName();
		const size_t playlist = api->find_or_create_playlist_unlocked(name, name.length());
		if (playlist == SIZE_MAX) return;

		api->playlist_clear(playlist);
		api->playlist_add_items(playlist, tracks, pfc::bit_array_false());
		api->set_active_playlist(playlist);
		api->playlist_set_focus_item(playlist, 0);
		if (!api->playlist_execute_default_action(playlist, 0)) {
			auto pb = playback_control::tryGet();
			if (pb.is_valid()) pb->start(playback_control::track_command_play);
		}
	}

	// =====================================================================
	// Context menu
	// =====================================================================

	void grid_window::showContextMenu(POINT ptScreen) {
		metadb_handle_list tracks = selectedTracks();

		HMENU menu = CreatePopupMenu();
		if (menu == nullptr) return;

		contextmenu_manager::ptr cm;
		if (tracks.get_count() > 0) {
			pfc::string8 label;
			const size_t selCount = [&]() {
				size_t n = 0;
				for (size_t i = 0; i < m_selected.size(); ++i) if (m_selected[i]) ++n;
				return n == 0 ? 1 : n;
				}();
			label << "Play";
			if (selCount > 1) label << " " << selCount << " albums";
			label << " (" << tracks.get_count() << " track" << (tracks.get_count() == 1 ? "" : "s") << ")";

			AppendMenuW(menu, MF_STRING, IDC_PLAY, widen(label).c_str());
			SetMenuDefaultItem(menu, IDC_PLAY, FALSE);
			AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

			try {
				cm = contextmenu_manager::g_create();
				cm->init_context(tracks, contextmenu_manager::flag_show_shortcuts);
				cm->win32_build_menu(menu, IDC_CM_BASE, IDC_CM_COUNT);
				AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
			} catch (...) {
				cm.release();
			}
		}

		HMENU mSize = CreatePopupMenu();
		for (size_t i = 0; i < k_sizePresetCount; ++i) {
			pfc::string8 text;
			text << k_sizeNames[i] << " (" << k_sizePresets[i] << " px)";
			AppendMenuW(mSize, MF_STRING | (m_config.thumbSize == k_sizePresets[i] ? MF_CHECKED : 0),
				IDC_SIZE_BASE + i, widen(text).c_str());
		}

		HMENU mSort = CreatePopupMenu();
		for (uint32_t i = 0; i < sort_mode_total; ++i) {
			AppendMenuW(mSort, MF_STRING | (m_config.sortMode == i ? MF_CHECKED : 0),
				IDC_SORT_BASE + i, widen(sortModeName(i)).c_str());
		}
		AppendMenuW(mSort, MF_SEPARATOR, 0, nullptr);
		AppendMenuW(mSort, MF_STRING | (m_config.sortReverse ? MF_CHECKED : 0),
			IDC_SORT_REVERSE, L"Reverse order");

		HMENU mView = CreatePopupMenu();
		AppendMenuW(mView, MF_POPUP, (UINT_PTR)mSize, L"Thumbnail size");
		AppendMenuW(mView, MF_POPUP, (UINT_PTR)mSort, L"Sort by");
		AppendMenuW(mView, MF_SEPARATOR, 0, nullptr);
		AppendMenuW(mView, MF_STRING | (m_config.showTitle ? MF_CHECKED : 0), IDC_SHOW_TITLE, L"Show title");
		AppendMenuW(mView, MF_STRING | (m_config.showArtist ? MF_CHECKED : 0), IDC_SHOW_ARTIST, L"Show artist");
		AppendMenuW(mView, MF_STRING | (m_config.showDate ? MF_CHECKED : 0), IDC_SHOW_DATE, L"Show date");
		AppendMenuW(mView, MF_SEPARATOR, 0, nullptr);
		AppendMenuW(mView, MF_STRING | (m_config.showHeader ? MF_CHECKED : 0), IDC_SHOW_HEADER,
			L"Show filter bar");
		if (!m_filter.is_empty()) {
			AppendMenuW(mView, MF_STRING, IDC_CLEAR_FILTER, L"Clear filter\tEsc");
		}
		AppendMenuW(mView, MF_STRING | (m_config.showDrawer ? MF_CHECKED : 0), IDC_SHOW_DRAWER,
			L"Show details drawer\tCtrl+D");
		AppendMenuW(mView, MF_SEPARATOR, 0, nullptr);
		AppendMenuW(mView, MF_STRING, IDC_REFRESH, L"Refresh now\tF5");

		AppendMenuW(menu, MF_POPUP, (UINT_PTR)mView, L"Album Grid");

		const int cmd = (int)TrackPopupMenuEx(menu,
			TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
			ptScreen.x, ptScreen.y, m_hwnd, nullptr);
		DestroyMenu(menu);

		if (cmd == 0) return;

		if (cmd >= IDC_CM_BASE) {
			if (cm.is_valid()) cm->execute_by_id((unsigned)(cmd - IDC_CM_BASE));
			return;
		}

		if (cmd >= IDC_SORT_BASE && cmd < IDC_SORT_BASE + (int)sort_mode_total) {
			config_t cfg = m_config;
			cfg.sortMode = (uint32_t)(cmd - IDC_SORT_BASE);
			setConfigAndRelayout(cfg, false);
			return;
		}

		if (cmd >= IDC_SIZE_BASE && cmd < IDC_SIZE_BASE + (int)k_sizePresetCount) {
			config_t cfg = m_config;
			cfg.thumbSize = k_sizePresets[cmd - IDC_SIZE_BASE];
			setConfigAndRelayout(cfg, true);
			return;
		}

		switch (cmd) {
		case IDC_PLAY:
			playSelection();
			break;
		case IDC_REFRESH:
			requestRefresh(true);
			break;
		case IDC_SORT_REVERSE: {
			config_t cfg = m_config; cfg.sortReverse = !cfg.sortReverse;
			setConfigAndRelayout(cfg, false);
			break;
		}
		case IDC_SHOW_TITLE: {
			config_t cfg = m_config; cfg.showTitle = !cfg.showTitle;
			setConfigAndRelayout(cfg, true);
			break;
		}
		case IDC_SHOW_ARTIST: {
			config_t cfg = m_config; cfg.showArtist = !cfg.showArtist;
			setConfigAndRelayout(cfg, true);
			break;
		}
		case IDC_SHOW_DATE: {
			config_t cfg = m_config; cfg.showDate = !cfg.showDate;
			setConfigAndRelayout(cfg, true);
			break;
		}
		case IDC_SHOW_HEADER: {
			config_t cfg = m_config; cfg.showHeader = !cfg.showHeader;
			setConfigAndRelayout(cfg, false);
			break;
		}
		case IDC_SHOW_DRAWER: {
			config_t cfg = m_config; cfg.showDrawer = !cfg.showDrawer;
			setConfigAndRelayout(cfg, false);
			break;
		}
		case IDC_CLEAR_FILTER:
			if (m_edit != nullptr) SetWindowTextW(m_edit, L"");
			break;
		default:
			break;
		}
	}

	void grid_window::setConfigAndRelayout(const config_t& cfg, bool reloadArt) {
		const uint32_t oldSort = m_config.sortMode;
		const bool oldReverse = m_config.sortReverse;
		const bool oldHeader = m_config.showHeader;
		m_config = cfg;
		m_config.sanitize();

		if (reloadArt) dropArtwork();

		if ((m_config.sortMode != oldSort || m_config.sortReverse != oldReverse) && !m_albums.empty()) {
			// Sorting permutes m_albums, so every index held elsewhere - the
			// FIFO cache order and any in-flight load - has to be retired.
			++m_artGeneration;
			for (album_t& a : m_albums) {
				a.loadOp.release();
				a.artRequested = false;
			}

			const scripts_t scripts = compileScripts(m_patterns, m_config);
			sortAlbums(m_albums, scripts);

			m_artOrder.clear();
			for (size_t i = 0; i < m_albums.size(); ++i) {
				if (m_albums[i].image.is_valid()) m_artOrder.push_back(i);
			}

			resetDrawer();
			m_scrollPos = 0;
			rebuildView(false);
		}

		if (m_config.showHeader != oldHeader) ensureHeaderControls();

		pushConfigToOwner();
		layoutHeaderControls();
		layoutScrollBars();
		m_bufferDirty = true;
		updateScrollBar();
		updateDrawerScrollBar();
		if (m_focus != SIZE_MAX) ensureVisible(m_focus);
		InvalidateRect(m_hwnd, nullptr, FALSE);
	}

	void grid_window::pushConfigToOwner() {
		if (m_owner != nullptr) m_owner->onConfigChanged(m_config);
	}

} // namespace albumgrid
