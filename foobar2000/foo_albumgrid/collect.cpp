#include "stdafx.h"
#include "grid.h"

namespace albumgrid {

	namespace {

		struct sort_spec_t {
			const char* key1;
			const char* key2;
			int dir1;
		};

		static const sort_spec_t k_sortSpecs[sort_mode_total] = {
			// sort_artist
			{ "$if2(%album artist%,%artist%)", "$if2(%date%,)|$if2(%album%,%title%)", 1 },
			// sort_album
			{ "$if2(%album%,%title%)", "$if2(%album artist%,%artist%)|$if2(%date%,)", 1 },
			// sort_date_desc
			{ "$if2(%date%,)", "$if2(%album artist%,%artist%)|$if2(%album%,%title%)", -1 },
			// sort_date_asc
			{ "$if2(%date%,)", "$if2(%album artist%,%artist%)|$if2(%album%,%title%)", 1 },
			// sort_added_desc
			{ "$if2(%added%,)", "$if2(%album artist%,%artist%)|$if2(%album%,%title%)", -1 },
			// sort_added_asc
			{ "$if2(%added%,)", "$if2(%album artist%,%artist%)|$if2(%album%,%title%)", 1 },
			// sort_track_count - the count itself is the key, so key1 is unused
			{ "", "$if2(%album artist%,%artist%)|$if2(%album%,%title%)", -1 },
			// sort_random - shuffled, keys unused
			{ "", "", 1 },
		};

		static titleformat_object::ptr compileOne(const char* spec) {
			titleformat_object::ptr obj;
			titleformat_compiler::get()->compile_safe_ex(obj, spec, "");
			return obj;
		}

		static void formatInto(metadb_handle_ptr handle, titleformat_object::ptr script, pfc::string8& out) {
			out.reset();
			if (handle.is_valid() && script.is_valid()) {
				handle->format_title(nullptr, out, script, nullptr);
			}
		}

		static pfc::string8 toLower(const char* in) {
			pfc::string8 out;
			pfc::stringToLowerAppend(out, in, SIZE_MAX);
			return out;
		}

		//! Folds a grouping key so that tags differing only in letter case or in
		//! leading / trailing / repeated whitespace still land in one group.
		//! Real libraries are full of "Abbey Road" vs "abbey road " and tiles
		//! splitting over that is exactly what this avoids.
		static std::string normalizeKey(const char* in) {
			pfc::string8 lower = toLower(in);
			std::string out;
			out.reserve(lower.length());
			bool gap = false;
			for (const char* p = lower.c_str(); *p != 0; ++p) {
				const unsigned char c = (unsigned char)*p;
				if (c <= 0x20) {              // any run of blanks becomes one space
					if (!out.empty()) gap = true;
					continue;
				}
				if (gap) { out.push_back(' '); gap = false; }
				out.push_back((char)c);
			}
			return out;
		}

		static std::wstring widen(const char* utf8) {
			if (utf8 == nullptr || *utf8 == 0) return std::wstring();
			pfc::stringcvt::string_wide_from_utf8 tmp(utf8);
			return std::wstring(tmp.get_ptr(), tmp.length());
		}

	} // namespace

	const char* sortModeName(uint32_t mode) {
		switch (mode) {
		case sort_album:       return "Album title";
		case sort_date_desc:   return "Date, newest first";
		case sort_date_asc:    return "Date, oldest first";
		case sort_added_desc:  return "Date added, newest first";
		case sort_added_asc:   return "Date added, oldest first";
		case sort_track_count: return "Track count, most first";
		case sort_random:      return "Random";
		case sort_artist:
		default:               return "Artist, then date";
		}
	}

	//! Short label for the header bar.
	const char* sortModeShortName(uint32_t mode) {
		switch (mode) {
		case sort_album:       return "Album";
		case sort_date_desc:   return "Newest";
		case sort_date_asc:    return "Oldest";
		case sort_added_desc:  return "Recently added";
		case sort_added_asc:   return "First added";
		case sort_track_count: return "Track count";
		case sort_random:      return "Random";
		case sort_artist:
		default:               return "Artist";
		}
	}

	void config_t::sanitize() {
		if (thumbSize < 48) thumbSize = 48;
		if (thumbSize > 480) thumbSize = 480;
		if (sortMode >= sort_mode_total) sortMode = sort_artist;
		if (drawerHeight < 110) drawerHeight = 110;
		if (drawerHeight > 900) drawerHeight = 900;
	}

	scripts_t compileScripts(const patterns_t& patterns, const config_t& config) {
		uint32_t sortMode = config.sortMode;
		if (sortMode >= sort_mode_total) sortMode = sort_artist;
		const sort_spec_t& spec = k_sortSpecs[sortMode];

		scripts_t s;
		s.group = compileOne(patterns.group);
		s.title = compileOne(patterns.title);
		s.artist = compileOne(patterns.artist);
		s.date = compileOne(patterns.date);
		s.genre = compileOne("$if2(%genre%,)");
		s.sort1 = compileOne(spec.key1);
		s.sort2 = compileOne(spec.key2);
		s.dir1 = spec.dir1;
		s.random = (sortMode == sort_random);
		s.byTrackCount = (sortMode == sort_track_count);
		s.reverse = config.sortReverse;

		// Order of tracks *inside* one tile. Applied per tile after grouping,
		// so the grouping key does not have to keep tracks adjacent in the
		// source list - which is what lets the key be folded (see normalizeKey).
		s.trackOrder = compileOne(
			"$num(%discnumber%,3)|$num(%tracknumber%,4)|%path%|$num(%subsong%,4)");
		return s;
	}

	void sortAlbums(std::vector<album_t>& albums, const scripts_t& scripts) {
		if (scripts.random) {
			std::mt19937 rng(std::random_device{}());
			std::shuffle(albums.begin(), albums.end(), rng);
			return;
		}

		for (album_t& a : albums) {
			metadb_handle_ptr rep = a.tracks.get_count() > 0 ? a.tracks[0] : metadb_handle_ptr();
			formatInto(rep, scripts.sort1, a.sortKey1);
			formatInto(rep, scripts.sort2, a.sortKey2);
		}

		if (scripts.byTrackCount) {
			std::stable_sort(albums.begin(), albums.end(), [](const album_t& a, const album_t& b) {
				const size_t ca = a.tracks.get_count(), cb = b.tracks.get_count();
				if (ca != cb) return ca > cb;
				return pfc::naturalSortCompareI(a.sortKey2, b.sortKey2) < 0;
			});
		} else {
			const int dir = scripts.dir1;
			std::stable_sort(albums.begin(), albums.end(), [dir](const album_t& a, const album_t& b) {
				const bool e1 = a.sortKey1.is_empty(), e2 = b.sortKey1.is_empty();
				if (e1 != e2) return e2;   // tiles with no primary key go last
				if (!e1) {
					const int c = pfc::naturalSortCompareI(a.sortKey1, b.sortKey1);
					if (c != 0) return dir < 0 ? (c > 0) : (c < 0);
				}
				const int c2 = pfc::naturalSortCompareI(a.sortKey2, b.sortKey2);
				if (c2 != 0) return c2 < 0;
				return false;
			});
		}

		if (scripts.reverse) std::reverse(albums.begin(), albums.end());
	}

	void buildAlbums(metadb_handle_list_cref tracksIn, const scripts_t& scripts,
		std::function<void(albums_ptr)> done) {

		// Copy now; the worker thread owns this snapshot.
		auto source = std::make_shared<metadb_handle_list>(tracksIn);

		fb2k::inWorkerThread([source, scripts, done]() {
			albums_ptr result = std::make_shared<std::vector<album_t>>();
			try {
				metadb_handle_list& tracks = *source;
				const size_t count = tracks.get_count();
				std::vector<album_t>& albums = *result;
				albums.reserve(count / 8 + 8);

				std::unordered_map<std::string, size_t> index;
				index.reserve(count / 4 + 8);

				pfc::string8 key;
				for (size_t i = 0; i < count; ++i) {
					metadb_handle_ptr handle = tracks[i];
					formatInto(handle, scripts.group, key);

					std::string k = normalizeKey(key);
					if (k.empty()) continue;      // nothing to group on, skip the track

					auto it = index.find(k);
					size_t slot;
					if (it == index.end()) {
						slot = albums.size();
						index.emplace(std::move(k), slot);
						albums.emplace_back();
					} else {
						slot = it->second;
					}
					albums[slot].tracks.add_item(handle);
				}

				pfc::string8 otherArtist;
				for (album_t& a : albums) {
					// Disc / track order within the tile.
					if (a.tracks.get_count() > 1 && scripts.trackOrder.is_valid()) {
						a.tracks.sort_by_format(scripts.trackOrder, nullptr);
					}

					metadb_handle_ptr rep = a.tracks[0];
					formatInto(rep, scripts.title, a.title);
					formatInto(rep, scripts.artist, a.artist);
					formatInto(rep, scripts.date, a.date);

					// One album title can now legitimately cover several
					// artists (a compilation, or tracks with no album artist
					// tag). Say so instead of showing whichever artist happened
					// to come first.
					if (a.tracks.get_count() > 1 && scripts.artist.is_valid()) {
						for (size_t i = 1; i < a.tracks.get_count(); ++i) {
							formatInto(a.tracks[i], scripts.artist, otherArtist);
							if (pfc::stringCompareCaseInsensitive(otherArtist, a.artist) != 0) {
								a.artist = "Various artists";
								break;
							}
						}
					}

					formatInto(rep, scripts.genre, a.genre);

					// Running time, shown in the details drawer.
					a.lengthSeconds = 0;
					for (size_t t = 0; t < a.tracks.get_count(); ++t) {
						const double len = a.tracks[t]->get_length();
						if (len > 0) a.lengthSeconds += len;
					}

					a.searchKey = toLower(a.title);

					// One haystack for the filter box, covering all three lines.
					pfc::string8 hay;
					hay << a.title << "\x01" << a.artist << "\x01" << a.date;
					a.filterKey = toLower(hay);

					// Widen once here, on the worker thread, so painting a cell
					// never has to convert UTF-8 or allocate.
					a.wTitle = widen(a.title);
					a.wArtist = widen(a.artist);
					a.wDate = widen(a.date);
				}

				sortAlbums(albums, scripts);
			} catch (...) {
				result = std::make_shared<std::vector<album_t>>();
			}

			fb2k::inMainThread([result, done]() { done(result); });
		});
	}

} // namespace albumgrid
