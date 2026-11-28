#include "stdafx.h"
#include "grid.h"

namespace albumgrid {

	// Our UI element's identity. Do not reuse this GUID in other components.
	const GUID guid_element =
	{ 0x7b4c91de, 0x2f06, 0x4a3d, { 0x8e, 0x55, 0x61, 0xd2, 0x90, 0x4f, 0xb7, 0x3a } };

	// Version 1 stopped after showDate; version 2 appends the filter bar and
	// reverse-order flags. Older layouts still load, they just take the
	// defaults for the fields they do not carry.
	// Version 3 appends the details drawer fields.
	static constexpr uint32_t k_configVersion = 3;

	config_t parseConfig(ui_element_config::ptr cfg) {
		config_t out;
		if (cfg.is_empty()) return out;
		try {
			ui_element_config_parser parser(cfg);
			uint32_t version = 0;
			parser >> version;
			if (version >= 1) {
				uint32_t thumbSize = out.thumbSize, sortMode = out.sortMode;
				bool showTitle = out.showTitle, showArtist = out.showArtist, showDate = out.showDate;
				parser >> thumbSize >> sortMode >> showTitle >> showArtist >> showDate;
				out.thumbSize = thumbSize;
				out.sortMode = sortMode;
				out.showTitle = showTitle;
				out.showArtist = showArtist;
				out.showDate = showDate;
			}
			if (version >= 2) {
				bool showHeader = out.showHeader, sortReverse = out.sortReverse;
				parser >> showHeader >> sortReverse;
				out.showHeader = showHeader;
				out.sortReverse = sortReverse;
			}
			if (version >= 3) {
				bool showDrawer = out.showDrawer;
				uint32_t drawerHeight = out.drawerHeight;
				parser >> showDrawer >> drawerHeight;
				out.showDrawer = showDrawer;
				out.drawerHeight = drawerHeight;
			}
		} catch (...) {
			out = config_t();
		}
		out.sanitize();
		return out;
	}

	ui_element_config::ptr buildConfig(const config_t& cfg) {
		ui_element_config_builder builder;
		builder << k_configVersion
			<< cfg.thumbSize
			<< cfg.sortMode
			<< cfg.showTitle
			<< cfg.showArtist
			<< cfg.showDate
			<< cfg.showHeader
			<< cfg.sortReverse
			<< cfg.showDrawer
			<< cfg.drawerHeight;
		return builder.finish(guid_element);
	}

	// ---------------------------------------------------------------------
	// ui_element_instance
	// ---------------------------------------------------------------------

	elem_instance::elem_instance(ui_element_config::ptr cfg, ui_element_instance_callback::ptr callback)
		: m_config(parseConfig(cfg)), m_callback(callback) {}

	elem_instance::~elem_instance() {
		if (m_window != nullptr) {
			m_window->detachOwner();
			grid_window* w = m_window;
			m_window = nullptr;
			w->destroy();
		}
	}

	void elem_instance::initializeWindow(HWND parent) {
		m_window = grid_window::create(parent, this, m_callback, m_config);
		if (m_window == nullptr) throw exception_win32(GetLastError());
	}

	fb2k::hwnd_t elem_instance::get_wnd() {
		return m_window != nullptr ? m_window->hwnd() : nullptr;
	}

	void elem_instance::set_configuration(ui_element_config::ptr data) {
		m_config = parseConfig(data);
		// Elements are normally re-instantiated when their configuration
		// changes, so there is nothing to push into a live window here.
	}

	ui_element_config::ptr elem_instance::get_configuration() {
		return buildConfig(m_config);
	}

	void elem_instance::notify(const GUID& what, t_size, const void*, t_size) {
		if (m_window == nullptr) return;
		if (what == ui_element_notify_colors_changed) m_window->onColorsChanged();
		else if (what == ui_element_notify_font_changed) m_window->onFontChanged();
	}

	void elem_instance::set_default_focus() {
		if (m_window != nullptr && m_window->hwnd() != nullptr) SetFocus(m_window->hwnd());
	}

	// ---------------------------------------------------------------------
	// ui_element
	// ---------------------------------------------------------------------

	namespace {

		class elem_factory : public ui_element_v2 {
		public:
			GUID get_guid() override { return guid_element; }
			GUID get_subclass() override { return ui_element_subclass_media_library_viewers; }
			void get_name(pfc::string_base& out) override { out = "Album Grid"; }

			ui_element_instance_ptr instantiate(fb2k::hwnd_t parent, ui_element_config::ptr cfg,
				ui_element_instance_callback_ptr callback) override {
				auto obj = fb2k::service_new<elem_instance>(cfg, callback);
				obj->initializeWindow(parent);
				return obj;
			}

			ui_element_config::ptr get_default_configuration() override {
				return buildConfig(config_t());
			}

			ui_element_children_enumerator_ptr enumerate_children(ui_element_config::ptr) override {
				return nullptr;
			}

			bool get_description(pfc::string_base& out) override {
				out = "Shows every album and single in your Media Library as a grid of covers "
					"with title, artist and date.";
				return true;
			}

			t_uint32 get_flags() override { return KFlagHavePopupCommand; }
			bool bump() override { return false; }

			bool get_popup_specs(ui_size& defSize, pfc::string_base& title) override {
				defSize.cx = 900;
				defSize.cy = 640;
				title = "Album Grid";
				return true;
			}

			void get_menu_command_name(pfc::string_base& out) override { out = "Album Grid"; }

			bool get_menu_command_description(pfc::string_base& out) override {
				out = "Opens the Album Grid window.";
				return true;
			}
		};

		static service_factory_single_t<elem_factory> g_elem_factory;

	} // namespace

} // namespace albumgrid
