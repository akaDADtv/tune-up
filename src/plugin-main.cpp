/*
Tune-Up
Copyright (C) 2026 akaDAD

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <plugin-support.h>

#include "browser-panel.hpp"
#include "tuneup-bridge.hpp"

#include <QDialog>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

static const char *DISPLAY_VERSION = "beta 00.01.01";

/* ------------------------------------------------------------------ */
/* Data collected by the scan                                          */

struct Placement {
	std::string scene;
	bool visible = true;
	bool lanczos = false;
	double drawnW = 0.0;
	double drawnH = 0.0;
};

struct FilterInfo {
	std::string name;
	std::string kind;
	bool enabled = true;
};

/* "Shut down / unload when not visible" style setting */
enum class HiddenSetting { NotApplicable, On, Off };

struct SourceInfo {
	std::string name;
	std::string uuid;
	bool inGroup = false; /* sits inside a group, whether or not the group is in a scene */
	std::string id;
	std::string typeLabel;
	bool hasVideo = false;
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<Placement> placements;
	std::vector<FilterInfo> filters;
	HiddenSetting hidden = HiddenSetting::NotApplicable;
	std::string hiddenLabel;
	std::string target; /* URL, file path or device the source points at */
	bool isLocalFile = false;
	int64_t fileBytes = -1;
	int fileCount = 0;
	bool browserCustomFps = false;
	int browserFps = 0;
	int browserW = 0;
	int browserH = 0;
};

struct ScanData {
	std::vector<obs_source_t *> order;
	std::map<obs_source_t *, SourceInfo> sources;
	size_t sceneCount = 0;
};

struct ItemEnumCtx {
	ScanData *data;
	std::string scene;
};

/* ------------------------------------------------------------------ */
/* Helpers                                                             */

static std::string safe(const char *s)
{
	return s ? std::string(s) : std::string();
}

static std::string html(const std::string &in)
{
	std::string out;
	out.reserve(in.size());
	for (char c : in) {
		switch (c) {
		case '&':
			out += "&amp;";
			break;
		case '<':
			out += "&lt;";
			break;
		case '>':
			out += "&gt;";
			break;
		case '"':
			out += "&quot;";
			break;
		default:
			out += c;
		}
	}
	return out;
}

static std::string bytesText(int64_t bytes)
{
	if (bytes < 0)
		return "";
	char buf[64];
	const double b = (double)bytes;
	if (b >= 1024.0 * 1024.0 * 1024.0)
		snprintf(buf, sizeof(buf), "%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
	else if (b >= 1024.0 * 1024.0)
		snprintf(buf, sizeof(buf), "%.1f MB", b / (1024.0 * 1024.0));
	else if (b >= 1024.0)
		snprintf(buf, sizeof(buf), "%.0f KB", b / 1024.0);
	else
		snprintf(buf, sizeof(buf), "%lld bytes", (long long)bytes);
	return buf;
}

static std::string typeLabelFor(const std::string &id, obs_source_t *source)
{
	if (id == "browser_source")
		return "Browser";
	if (id == "image_source")
		return "Image";
	if (id == "slideshow")
		return "Image Slide Show";
	if (id == "ffmpeg_source")
		return "Media";
	if (id == "vlc_source")
		return "VLC Video";
	if (id == "dshow_input")
		return "Video Capture Device";
	if (id == "monitor_capture")
		return "Display Capture";
	if (id == "window_capture")
		return "Window Capture";
	if (id == "game_capture")
		return "Game Capture";
	const char *display = obs_source_get_display_name(obs_source_get_id(source));
	return display ? std::string(display) : id;
}

static void filterEnum(obs_source_t *, obs_source_t *filter, void *param)
{
	auto *list = static_cast<std::vector<FilterInfo> *>(param);
	FilterInfo f;
	f.name = safe(obs_source_get_name(filter));
	const char *display = obs_source_get_display_name(obs_source_get_id(filter));
	f.kind = display ? std::string(display) : safe(obs_source_get_unversioned_id(filter));
	f.enabled = obs_source_enabled(filter);
	list->push_back(f);
}

static void readSettings(obs_source_t *source, SourceInfo &info)
{
	obs_data_t *s = obs_source_get_settings(source);
	if (!s)
		return;

	if (info.id == "browser_source") {
		info.isLocalFile = obs_data_get_bool(s, "is_local_file");
		info.target = safe(obs_data_get_string(s, info.isLocalFile ? "local_file" : "url"));
		info.hidden = obs_data_get_bool(s, "shutdown") ? HiddenSetting::On : HiddenSetting::Off;
		info.hiddenLabel = "Shutdown source when not visible";
		info.browserCustomFps = obs_data_get_bool(s, "fps_custom");
		info.browserFps = (int)obs_data_get_int(s, "fps");
		info.browserW = (int)obs_data_get_int(s, "width");
		info.browserH = (int)obs_data_get_int(s, "height");
	} else if (info.id == "image_source") {
		info.isLocalFile = true;
		info.target = safe(obs_data_get_string(s, "file"));
		info.hidden = obs_data_get_bool(s, "unload") ? HiddenSetting::On : HiddenSetting::Off;
		info.hiddenLabel = "Unload image when not showing";
	} else if (info.id == "ffmpeg_source") {
		info.isLocalFile = obs_data_get_bool(s, "is_local_file");
		info.target = safe(obs_data_get_string(s, info.isLocalFile ? "local_file" : "input"));
		info.hidden = obs_data_get_bool(s, "close_when_inactive") ? HiddenSetting::On : HiddenSetting::Off;
		info.hiddenLabel = "Close file when inactive";
	} else if (info.id == "dshow_input") {
		info.target = safe(obs_data_get_string(s, "video_device_id"));
		info.hidden = obs_data_get_bool(s, "deactivate_when_not_showing") ? HiddenSetting::On
										  : HiddenSetting::Off;
		info.hiddenLabel = "Deactivate when not showing";
	} else if (info.id == "slideshow" || info.id == "vlc_source") {
		const char *key = info.id == "slideshow" ? "files" : "playlist";
		obs_data_array_t *arr = obs_data_get_array(s, key);
		int64_t total = 0;
		const size_t count = arr ? obs_data_array_count(arr) : 0;
		for (size_t i = 0; i < count; i++) {
			obs_data_t *item = obs_data_array_item(arr, i);
			const char *path = obs_data_get_string(item, "value");
			if (path && *path) {
				const int64_t size = os_get_file_size(path);
				if (size > 0)
					total += size;
				info.fileCount++;
			}
			obs_data_release(item);
		}
		if (arr)
			obs_data_array_release(arr);
		if (info.fileCount > 0)
			info.fileBytes = total;
	}

	if (info.isLocalFile && !info.target.empty())
		info.fileBytes = os_get_file_size(info.target.c_str());

	obs_data_release(s);
}

static SourceInfo &addSource(ScanData &data, obs_source_t *source)
{
	auto found = data.sources.find(source);
	if (found != data.sources.end())
		return found->second;

	SourceInfo info;
	info.name = safe(obs_source_get_name(source));
	info.uuid = safe(obs_source_get_uuid(source));
	info.id = safe(obs_source_get_unversioned_id(source));
	info.typeLabel = typeLabelFor(info.id, source);
	info.hasVideo = (obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) != 0;
	info.width = obs_source_get_width(source);
	info.height = obs_source_get_height(source);
	obs_source_enum_filters(source, filterEnum, &info.filters);
	readSettings(source, info);

	data.order.push_back(source);
	return data.sources.emplace(source, info).first->second;
}

static bool itemEnum(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *ctx = static_cast<ItemEnumCtx *>(param);

	if (obs_sceneitem_is_group(item)) {
		obs_sceneitem_group_enum_items(item, itemEnum, param);
		return true;
	}

	obs_source_t *source = obs_sceneitem_get_source(item);
	if (!source)
		return true;
	/* Nested scenes are covered when that scene itself is scanned. */
	if (obs_source_get_type(source) == OBS_SOURCE_TYPE_SCENE)
		return true;

	SourceInfo &info = addSource(*ctx->data, source);

	Placement p;
	p.scene = ctx->scene;
	p.visible = obs_sceneitem_visible(item);
	p.lanczos = obs_sceneitem_get_scale_filter(item) == OBS_SCALE_LANCZOS;

	if (obs_sceneitem_get_bounds_type(item) != OBS_BOUNDS_NONE) {
		struct vec2 bounds;
		obs_sceneitem_get_bounds(item, &bounds);
		p.drawnW = bounds.x;
		p.drawnH = bounds.y;
	} else {
		struct vec2 scale;
		obs_sceneitem_get_scale(item, &scale);
		p.drawnW = std::fabs((double)scale.x) * (double)info.width;
		p.drawnH = std::fabs((double)scale.y) * (double)info.height;
	}

	info.placements.push_back(p);
	return true;
}

static bool groupMemberEnum(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *data = static_cast<ScanData *>(param);
	obs_source_t *source = obs_sceneitem_get_source(item);
	if (source && obs_source_get_type(source) == OBS_SOURCE_TYPE_INPUT)
		addSource(*data, source).inGroup = true;
	return true;
}

static bool sceneEnum(void *param, obs_source_t *sceneSource)
{
	auto *data = static_cast<ScanData *>(param);
	if (obs_source_is_group(sceneSource)) {
		/* Groups aren't scanned as scenes, but what is inside one is
		 * remembered so it is never reported as unknown. */
		obs_scene_t *group = obs_group_from_source(sceneSource);
		if (group)
			obs_scene_enum_items(group, groupMemberEnum, data);
		return true;
	}
	obs_scene_t *scene = obs_scene_from_source(sceneSource);
	if (!scene)
		return true;

	data->sceneCount++;
	ItemEnumCtx ctx;
	ctx.data = data;
	ctx.scene = safe(obs_source_get_name(sceneSource));
	obs_scene_enum_items(scene, itemEnum, &ctx);
	return true;
}

static bool inputEnum(void *param, obs_source_t *source)
{
	auto *data = static_cast<ScanData *>(param);
	if (obs_source_is_group(source) || obs_source_get_type(source) != OBS_SOURCE_TYPE_INPUT)
		return true;
	addSource(*data, source);
	return true;
}

/* Unique scene names a source appears in, in first-seen order. */
static std::vector<std::string> scenesOf(const SourceInfo &info)
{
	std::vector<std::string> out;
	for (const Placement &p : info.placements) {
		if (std::find(out.begin(), out.end(), p.scene) == out.end())
			out.push_back(p.scene);
	}
	return out;
}

static std::string joinNames(const std::vector<std::string> &names)
{
	std::string out;
	for (size_t i = 0; i < names.size(); i++) {
		if (i)
			out += ", ";
		out += names[i];
	}
	return out;
}

/* ------------------------------------------------------------------ */
/* Checks                                                              */

/* Sources the streamer chose to hide from the report. Saved between runs. */
static std::set<std::string> hiddenUuids;

/* Whole cards the streamer chose to hide, by the card's key. */
static std::set<std::string> hiddenCards;

static bool isHidden(const SourceInfo &s)
{
	return !s.uuid.empty() && hiddenUuids.count(s.uuid) > 0;
}

struct GroupDef {
	const char *key;
	int rank;
	const char *severity; /* high, medium, low, info */
	const char *one;      /* title when there is one item */
	const char *many;     /* title when there are several; %zu is the count */
	const char *advice;
};

/* Listed in the order they appear in the report. */
static const GroupDef GROUP_DEFS[] = {
	{"video_scale", 0, "high", "Canvas and output are different sizes", "Canvas and output are different sizes",
	 "Every frame is rescaled on the GPU. If you don't need the larger canvas, set Base and Output to the same "
	 "resolution in Settings > Video."},
	{"cameras", 1, "medium", "1 camera stays active when it isn't shown",
	 "%zu cameras stay active when they aren't shown",
	 "Turn on \"Deactivate when not showing\" in each camera's properties. The camera then takes a moment to start "
	 "when its scene is shown."},
	{"dup_live", 2, "medium", "1 camera, page or video is loaded more than once",
	 "%zu cameras, pages or videos are loaded more than once",
	 "Each line is a set of separate sources pointing at the same thing, and each one runs on its own. If they "
	 "don't need different settings or filters, keep one and use Add Existing to place it in the other scenes."},
	{"media", 3, "medium", "1 video stays open when it isn't shown", "%zu videos stay open when they aren't shown",
	 "Turn on \"Close file when inactive\" in each one's properties. If a hotkey or redemption shows it on demand, "
	 "it will take a moment longer to start."},
	{"browser", 4, "medium", "1 browser source keeps running when it isn't shown",
	 "%zu browser sources keep running when they aren't shown",
	 "Turn on \"Shutdown source when not visible\" for the ones that don't need to keep running. The page reloads "
	 "each time it is shown."},
	{"browser_heavy", 5, "low", "1 browser source is set higher than it needs to be",
	 "%zu browser sources are set higher than they need to be",
	 "Lower the custom FPS, or set the width and height no larger than the page needs."},
	{"oversized", 6, "low", "1 source is much larger than it is shown",
	 "%zu sources are much larger than they are shown",
	 "Resize the file, page or camera output closer to the size it is shown at."},
	{"big_images", 7, "low", "1 large image stays loaded when it isn't shown",
	 "%zu large images stay loaded when they aren't shown",
	 "Turn on \"Unload image when not showing\" in each one's properties. This only saves memory."},
	{"dup_images", 8, "low", "1 large image is loaded more than once", "%zu large images are loaded more than once",
	 "Each line is a set of separate sources using the same file. Keep one and use Add Existing to place it in the "
	 "other scenes. This only saves memory."},
	{"lanczos", 9, "low", "1 source uses Lanczos scale filtering", "%zu sources use Lanczos scale filtering",
	 "Lanczos is the most expensive scale filter. Right-click the source > Scale Filtering and pick Bicubic or "
	 "Bilinear unless you need the sharper result."},
	{"display_capture", 10, "low", "1 Display Capture source", "%zu Display Capture sources",
	 "Display Capture is usually the most expensive capture type. Use Game Capture for games, or Window Capture for "
	 "a single app, where they work."},
	{"filters", 11, "low", "1 source has four or more filters", "%zu sources have four or more filters",
	 "Each filter runs on every frame. Remove or disable any you don't need."},
	{"slideshow", 12, "low", "1 image slide show", "%zu image slide shows",
	 "Slide shows hold their images in memory. Trim the list or use smaller images."},
	{"unused", 13, "low", "1 source is unknown", "%zu sources are unknown",
	 "Tune-Up couldn't find these in any scene. They may be used by a plug-in, another canvas or another "
	 "source, so check before removing anything."},
	{"alerts", 14, "info", "1 alert or widget page keeps running in the background",
	 "%zu alert and widget pages keep running in the background",
	 "This is usually right. Alerts, goals and counters need to keep running to catch events, so leave "
	 "\"Shutdown source when not visible\" off for these. They are listed so you can spot any you no longer use."},
};

struct GroupItem {
	std::string name;
	std::string uuids; /* comma separated; empty when the row is not a source */
	std::string detail;
};

struct Group {
	const GroupDef *def = nullptr;
	std::vector<GroupItem> items;
};

/* Images smaller than this in memory are not worth flagging. */
static const double IMAGE_MEMORY_FLOOR = 8.0 * 1024.0 * 1024.0;

static std::string lower(const std::string &in)
{
	std::string out = in;
	for (char &c : out) {
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
	}
	return out;
}

/* Pages that normally have to keep running to catch events. A guess from
 * the source name and the service it loads from, so these are listed, not
 * hidden. */
static bool looksLikeAlert(const SourceInfo &s)
{
	static const char *NAME_WORDS[] = {"alert", "follow", "sub",    "dono",      "donat",   "cheer", "raid", "host",
					   "tts",   "goal",   "member", "superchat", "counter", "timer", "chat"};
	static const char *SERVICES[] = {"streamelements", "streamlabs", "soundalerts", "tts.monster", "ttsmonster",
					 "playstream",     "throne.com", "tipeee",      "botrix",      "pally.gg"};
	const std::string name = lower(s.name);
	for (const char *word : NAME_WORDS) {
		if (name.find(word) != std::string::npos)
			return true;
	}
	if (!s.isLocalFile) {
		const std::string address = lower(s.target);
		for (const char *service : SERVICES) {
			if (address.find(service) != std::string::npos)
				return true;
		}
	}
	return false;
}

/* What to print for a source's target. Web addresses often carry private
 * keys, so only the site name is shown for those. */
static std::string targetLabel(const SourceInfo &s)
{
	if (s.id != "browser_source" || s.isLocalFile)
		return s.target;
	std::string t = s.target;
	const size_t scheme = t.find("://");
	if (scheme != std::string::npos)
		t = t.substr(scheme + 3);
	const size_t end = t.find_first_of("/?#");
	if (end != std::string::npos)
		t = t.substr(0, end);
	return t;
}

static std::vector<Group> runChecks(const ScanData &data, const obs_video_info &ovi, bool haveVideo)
{
	std::map<std::string, Group> found;
	auto add = [&found](const char *key, const std::string &name, const std::string &detail,
			    const std::string &uuids) {
		found[key].items.push_back({name, uuids, detail});
	};

	const double canvasFps = haveVideo && ovi.fps_den ? (double)ovi.fps_num / (double)ovi.fps_den : 0.0;
	char buf[320];

	if (haveVideo && (ovi.base_width != ovi.output_width || ovi.base_height != ovi.output_height)) {
		snprintf(buf, sizeof(buf), "Canvas %ux%u, output %ux%u%s", ovi.base_width, ovi.base_height,
			 ovi.output_width, ovi.output_height,
			 ovi.scale_type == OBS_SCALE_LANCZOS
				 ? ". The downscale filter is Lanczos, the most expensive one; Bicubic is cheaper"
				 : "");
		add("video_scale", "OBS video settings", buf, "");
	}

	/* Separate sources of the same type pointing at the same thing. */
	std::map<std::string, std::vector<const SourceInfo *>> byTarget;
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (!s.target.empty() && !isHidden(s))
			byTarget[s.id + "|" + s.target].push_back(&s);
	}
	for (const auto &entry : byTarget) {
		const std::vector<const SourceInfo *> &set = entry.second;
		if (set.size() < 2)
			continue;
		const SourceInfo &first = *set.front();
		std::vector<std::string> names;
		std::string uuids;
		for (const SourceInfo *s : set) {
			names.push_back(s->name);
			uuids += (uuids.empty() ? "" : ",") + s->uuid;
		}
		if (first.id == "image_source") {
			const double memory = (double)first.width * (double)first.height * 4.0;
			if (memory >= IMAGE_MEMORY_FLOOR)
				add("dup_images", joinNames(names),
				    targetLabel(first) + ", about " + bytesText((int64_t)memory) + " each", uuids);
		} else {
			add("dup_live", joinNames(names), targetLabel(first), uuids);
		}
	}

	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (!s.hasVideo || isHidden(s))
			continue;

		const std::vector<std::string> scenes = scenesOf(s);
		const bool inNoScene = scenes.empty();
		const bool inEveryScene = data.sceneCount > 0 && scenes.size() >= data.sceneCount;
		bool anyVisible = false;
		bool anyLanczos = false;
		double largestDrawn = 0.0;
		double largestW = 0.0;
		double largestH = 0.0;
		for (const Placement &p : s.placements) {
			anyVisible = anyVisible || p.visible;
			anyLanczos = anyLanczos || p.lanczos;
			if (p.drawnW * p.drawnH > largestDrawn) {
				largestDrawn = p.drawnW * p.drawnH;
				largestW = p.drawnW;
				largestH = p.drawnH;
			}
		}

		const bool isImage = s.id == "image_source";
		const double pixels = (double)s.width * (double)s.height;
		const double memory = pixels * 4.0;
		const bool worthFlagging = !isImage || memory >= IMAGE_MEMORY_FLOOR;

		/* Much larger than it is ever shown. */
		const bool sizedType = isImage || s.id == "ffmpeg_source" || s.id == "browser_source" ||
				       s.id == "dshow_input";
		const bool bigEnough = isImage ? memory >= IMAGE_MEMORY_FLOOR : pixels >= 1280.0 * 720.0;
		const bool oversized = sizedType && bigEnough && largestDrawn > 0.0 && pixels >= largestDrawn * 4.0;
		if (oversized) {
			snprintf(buf, sizeof(buf), "%ux%u, shown at about %.0fx%.0f", s.width, s.height, largestW,
				 largestH);
			add("oversized", s.name, buf, s.uuid);
		}

		/* Still running or loaded while not on screen. */
		const bool runsWhenHidden = s.hidden == HiddenSetting::Off && !inNoScene &&
					    (!anyVisible || !inEveryScene);
		if (runsWhenHidden) {
			const std::string where = anyVisible ? "" : "hidden in every scene it is in";
			if (s.id == "dshow_input") {
				add("cameras", s.name, where, s.uuid);
			} else if (s.id == "ffmpeg_source") {
				add("media", s.name, where, s.uuid);
			} else if (s.id == "browser_source") {
				add(looksLikeAlert(s) ? "alerts" : "browser", s.name, where, s.uuid);
			} else if (isImage && worthFlagging && !oversized) {
				add("big_images", s.name, "about " + bytesText((int64_t)memory), s.uuid);
			}
		}

		if (inNoScene && worthFlagging && !s.inGroup && s.id != "group")
			add("unused", s.name, s.typeLabel, s.uuid);

		if (s.id == "slideshow" && s.fileCount > 0)
			add("slideshow", s.name,
			    std::to_string(s.fileCount) + " files, " + bytesText(s.fileBytes) + " on disk", s.uuid);

		if (s.id == "monitor_capture")
			add("display_capture", s.name, joinNames(scenes), s.uuid);

		if (anyLanczos)
			add("lanczos", s.name, "", s.uuid);

		if (s.id == "browser_source") {
			std::string heavy;
			if (s.browserCustomFps && canvasFps > 0.0 && (double)s.browserFps > canvasFps + 0.5) {
				snprintf(buf, sizeof(buf), "%d FPS while OBS runs at %.0f", s.browserFps, canvasFps);
				heavy = buf;
			}
			if (haveVideo &&
			    ((uint32_t)s.browserW > ovi.base_width || (uint32_t)s.browserH > ovi.base_height)) {
				snprintf(buf, sizeof(buf), "%s%dx%d page on a %ux%u canvas", heavy.empty() ? "" : "; ",
					 s.browserW, s.browserH, ovi.base_width, ovi.base_height);
				heavy += buf;
			}
			if (!heavy.empty())
				add("browser_heavy", s.name, heavy, s.uuid);
		}

		size_t enabledFilters = 0;
		for (const FilterInfo &f : s.filters) {
			if (f.enabled)
				enabledFilters++;
		}
		if (enabledFilters >= 4)
			add("filters", s.name, std::to_string(enabledFilters) + " filters", s.uuid);
	}

	std::vector<Group> groups;
	for (const GroupDef &def : GROUP_DEFS) {
		auto hit = found.find(def.key);
		if (hit == found.end() || hit->second.items.empty())
			continue;
		hit->second.def = &def;
		groups.push_back(hit->second);
	}
	return groups;
}

/* ------------------------------------------------------------------ */
/* Report                                                              */

/* True when changing the scene would change a running stream or recording. */
static bool blocksSceneSwitch()
{
	const bool busy = obs_frontend_streaming_active() || obs_frontend_recording_active();
	return busy && !obs_frontend_preview_program_mode_active();
}

static std::string buildReport(const ScanData &data, const std::vector<Group> &groups, const obs_video_info &ovi,
			       bool haveVideo)
{
	std::string h;
	h += "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Tune-Up report</title><style>"
	     "body{font-family:Inter,Segoe UI,Arial,sans-serif;background:#0e1014;color:#e9edf2;margin:24px auto;"
	     "max-width:980px;padding:0 20px;font-size:14px;line-height:1.45}"
	     "h1{font-size:22px;margin:0 0 4px}"
	     "h2{font-size:12px;letter-spacing:.08em;text-transform:uppercase;color:#8c95a3;margin:26px 2px 8px}"
	     ".meta{color:#8c95a3;font-size:13px}"
	     ".card{background:#181c23;border-radius:12px;border-left:4px solid #14D9C4;padding:12px 15px;"
	     "margin-bottom:9px}"
	     ".high{border-left-color:#FF453A}.medium{border-left-color:#FF9F0A}.low{border-left-color:#FFD60A}"
	     ".info{border-left-color:#2E9BFF}"
	     ".row{display:flex;justify-content:space-between;gap:12px;align-items:baseline}"
	     ".title{font-weight:600;font-size:15px}"
	     ".tag{font-size:11px;font-weight:700;letter-spacing:.06em;text-transform:uppercase;white-space:nowrap}"
	     ".t-high{color:#FF453A}.t-medium{color:#FF9F0A}.t-low{color:#FFD60A}.t-info{color:#2E9BFF}"
	     ".advice{color:#aab2bf;margin-top:3px}"
	     "ul{margin:8px 0 0;padding:0;list-style:none}"
	     "li{padding:4px 0;border-top:1px solid #232831}"
	     "li span{color:#8c95a3}"
	     "details{margin-top:8px}summary{cursor:pointer;color:#c9d0da}"
	     "table{border-collapse:collapse;width:100%;font-size:13px;margin-top:8px}"
	     "th,td{text-align:left;padding:6px 8px;border-bottom:1px solid #232831;vertical-align:top}"
	     "th{color:#8c95a3;font-weight:600}"
	     ".off{color:#FF9F0A}.on{color:#3DFF7A}.dim{color:#8c95a3}"
	     ".right{display:flex;align-items:center;gap:10px}"
	     ".hidecard,.unhidecard{display:none;background:none;border:1px solid #2a303a;color:#c9d0da;"
	     "border-radius:7px;padding:1px 9px;font-size:12px;cursor:pointer}"
	     ".unhidecard{float:right;margin-left:10px}"
	     ".hidecard:hover,.unhidecard:hover{border-color:#14D9C4;color:#14D9C4}"
	     "body.inobs .hidecard,body.inobs .unhidecard{display:inline-block}"
	     ".hide,.unhide{display:none;float:right;background:none;border:1px solid #2a303a;color:#c9d0da;"
	     "border-radius:7px;padding:1px 9px;font-size:12px;cursor:pointer;margin-left:10px}"
	     ".hide:hover,.unhide:hover{border-color:#14D9C4;color:#14D9C4}"
	     "body.inobs .hide,body.inobs .unhide{display:inline-block}"
	     "body.inobs a.src{cursor:pointer;border-bottom:1px dotted #5b6472}"
	     "body.inobs a.src:hover{color:#14D9C4;border-bottom-color:#14D9C4}"
	     ".where{color:#8c95a3;font-size:12.5px;margin-top:2px}"
	     "</style></head><body data-live=\"";
	/* Switching scenes would change what viewers see, so the report says
	 * so instead when a stream or recording is running without Studio Mode. */
	h += blocksSceneSwitch() ? "1" : "0";
	h += "\">";

	char when[64] = "";
	const time_t now = time(nullptr);
	struct tm *local = localtime(&now);
	if (local)
		strftime(when, sizeof(when), "%m.%d.%y %H:%M", local);

	h += "<h1>Tune-Up report</h1><div class=\"meta\">Settings scan &middot; " + std::string(DISPLAY_VERSION) +
	     " &middot; " + when + "</div>";

	char line[256];
	if (haveVideo) {
		snprintf(line, sizeof(line),
			 "<div class=\"meta\">Canvas %ux%u &middot; Output %ux%u &middot; %.0f FPS &middot; "
			 "%zu scenes &middot; %zu sources</div>",
			 ovi.base_width, ovi.base_height, ovi.output_width, ovi.output_height,
			 ovi.fps_den ? (double)ovi.fps_num / (double)ovi.fps_den : 0.0, data.sceneCount,
			 data.order.size());
		h += line;
	}

	/* Which scenes each source is in, for the "In:" line under a name. */
	std::map<std::string, std::string> scenesByUuid;
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (!s.uuid.empty())
			scenesByUuid[s.uuid] = joinNames(scenesOf(s));
	}
	auto scenesFor = [&scenesByUuid](const std::string &uuids) {
		const std::string first = uuids.substr(0, uuids.find(','));
		auto hit = scenesByUuid.find(first);
		return hit == scenesByUuid.end() ? std::string() : hit->second;
	};

	h += "<h2>Things to look at</h2>";
	if (groups.empty())
		h += "<div class=\"dim\">Nothing flagged by the settings scan.</div>";

	/* Titles of the hidden cards, for the list at the bottom. */
	std::vector<std::pair<std::string, std::string>> hiddenCardTitles;

	for (const Group &g : groups) {
		const std::string sev = g.def->severity;
		std::string title = g.items.size() == 1 ? g.def->one : g.def->many;
		const size_t mark = title.find("%zu");
		if (mark != std::string::npos)
			title.replace(mark, 3, std::to_string(g.items.size()));

		if (hiddenCards.count(g.def->key) > 0) {
			hiddenCardTitles.push_back({g.def->key, title});
			continue;
		}

		h += "<div class=\"card group " + sev + "\" data-key=\"" + html(g.def->key) + "\" data-one=\"" +
		     html(g.def->one) + "\" data-many=\"" + html(g.def->many) +
		     "\"><div class=\"row\"><div class=\"title\">" + html(title) +
		     "</div><div class=\"right\"><button class=\"hidecard\">Hide</button><div class=\"tag t-" + sev +
		     "\">" + (sev == "info" ? "FYI" : html(sev)) + "</div></div></div>";
		h += "<div class=\"advice\">" + html(g.def->advice) + "</div>";

		std::string list = "<ul>";
		for (const GroupItem &item : g.items) {
			list += "<li data-uuids=\"" + html(item.uuids) + "\" data-name=\"" + html(item.name) +
				"\" data-scenes=\"" + html(scenesFor(item.uuids)) + "\">";
			if (!item.uuids.empty())
				list += "<button class=\"hide\">Hide</button><a class=\"src\">" + html(item.name) +
					"</a>";
			else
				list += html(item.name);
			if (!item.detail.empty())
				list += " <span>&middot; " + html(item.detail) + "</span>";
			list += "</li>";
		}
		list += "</ul>";

		if (g.items.size() > 6)
			h += "<details><summary>Show all <b class=\"n\">" + std::to_string(g.items.size()) +
			     "</b></summary>" + list + "</details>";
		else
			h += list;
		h += "</div>";
	}

	size_t hiddenCount = 0;
	for (obs_source_t *key : data.order) {
		if (isHidden(data.sources.at(key)))
			hiddenCount++;
	}

	h += "<h2>Everything scanned</h2><div class=\"card\"><details><summary>All <b class=\"n\" id=\"allCount\">" +
	     std::to_string(data.order.size() - hiddenCount) +
	     "</b> sources</summary><table id=\"allTable\"><tr><th>Source</th><th>Type</th><th>Scenes</th>"
	     "<th>Stops when hidden</th><th>Size</th><th>File size</th><th>Est. image memory</th>"
	     "<th>Filters</th></tr>";
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (isHidden(s))
			continue;
		const std::vector<std::string> scenes = scenesOf(s);

		h += "<tr data-uuids=\"" + html(s.uuid) + "\" data-name=\"" + html(s.name) + "\" data-scenes=\"" +
		     html(joinNames(scenes)) + "\"><td>";
		if (s.uuid.empty())
			h += html(s.name);
		else
			h += "<button class=\"hide\">Hide</button><a class=\"src\">" + html(s.name) + "</a>";
		h += "</td><td>" + html(s.typeLabel) + "</td><td>";
		if (scenes.empty())
			h += s.hasVideo ? "<span class=\"off\">0</span>" : "<span class=\"dim\">audio only</span>";
		else
			h += std::to_string(scenes.size()) + ": " + html(joinNames(scenes));
		h += "</td><td>";
		if (s.hidden == HiddenSetting::On)
			h += "<span class=\"on\">Yes</span>";
		else if (s.hidden == HiddenSetting::Off)
			h += "<span class=\"off\">No</span>";
		else
			h += "<span class=\"dim\">n/a</span>";
		h += "</td><td>";
		if (s.width && s.height)
			h += std::to_string(s.width) + "x" + std::to_string(s.height);
		h += "</td><td>";
		if (s.fileBytes >= 0) {
			h += bytesText(s.fileBytes);
			if (s.fileCount > 0)
				h += " (" + std::to_string(s.fileCount) + " files)";
		} else if (s.isLocalFile && !s.target.empty()) {
			h += "<span class=\"off\">file not found</span>";
		}
		h += "</td><td>";
		if (s.id == "image_source" && s.width && s.height)
			h += bytesText((int64_t)s.width * (int64_t)s.height * 4);
		h += "</td><td>";
		for (size_t i = 0; i < s.filters.size(); i++) {
			if (i)
				h += "<br>";
			h += html(s.filters[i].kind);
			if (!s.filters[i].enabled)
				h += " <span class=\"dim\">(off)</span>";
		}
		h += "</td></tr>";
	}
	h += "</table></details></div>";

	/* Sources the streamer hid. Collapsed, at the bottom. */
	/* A hidden card that has nothing in it right now is still listed, so
	 * it can always be shown again. */
	for (const GroupDef &def : GROUP_DEFS) {
		if (hiddenCards.count(def.key) == 0)
			continue;
		bool listed = false;
		for (const auto &entry : hiddenCardTitles)
			listed = listed || entry.first == def.key;
		if (!listed) {
			std::string title = def.many;
			const size_t mark = title.find("%zu");
			if (mark != std::string::npos)
				title.replace(mark, 3, "0");
			hiddenCardTitles.push_back({def.key, title});
		}
	}

	h += "<h2>Hidden</h2><div class=\"card\"><details><summary>Hidden cards and sources (<b class=\"n\" "
	     "id=\"hiddenCount\">" +
	     std::to_string(hiddenCount + hiddenCardTitles.size()) +
	     "</b>)</summary><div class=\"advice\">Hidden cards and sources are left out of the report. Show puts "
	     "one back.</div><ul id=\"hiddenList\">";
	for (const auto &entry : hiddenCardTitles) {
		h += "<li data-card=\"" + html(entry.first) + "\"><button class=\"unhidecard\">Show</button>" +
		     html(entry.second) + " <span>&middot; whole card</span></li>";
	}
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (!isHidden(s))
			continue;
		h += "<li data-uuids=\"" + html(s.uuid) + "\"><button class=\"unhide\">Show</button>" + html(s.name) +
		     " <span>&middot; " + html(s.typeLabel) + "</span></li>";
	}
	h += "</ul></details></div>";

	/* Hide and Show buttons. They only work inside the Tune-Up window in
	 * OBS, where the plug-in reads the page title as a message. */
	h += "<script>(function(){"
	     "if(location.search.indexOf('inobs=1')<0)return;"
	     "document.body.classList.add('inobs');"
	     "var seq=0;function send(cmd,ids){seq++;document.title='tuneup|'+cmd+'|'+ids+'|'+seq;}"
	     "function num(id,d){var e=document.getElementById(id);e.textContent=String(Math.max(0,"
	     "parseInt(e.textContent,10)+d));}"
	     "function refresh(card){var n=card.querySelectorAll('li').length;"
	     "if(n===0){card.style.display='none';return;}"
	     "var t=n===1?card.getAttribute('data-one'):card.getAttribute('data-many').replace('%zu',n);"
	     "card.querySelector('.title').textContent=t;"
	     "var b=card.querySelector('summary .n');if(b)b.textContent=n;}"
	     "document.addEventListener('click',function(ev){var el=ev.target;"
	     "if(el.classList.contains('unhide')){send('show',el.parentNode.getAttribute('data-uuids'));return;}"
	     "if(el.classList.contains('unhidecard')){send('showcard',el.parentNode.getAttribute('data-card'));"
	     "return;}"
	     "if(el.classList.contains('hidecard')){var c=el.closest('.group');var k=c.getAttribute('data-key');"
	     "send('hidecard',k);var hl=document.createElement('li');hl.setAttribute('data-card',k);"
	     "var hb=document.createElement('button');hb.className='unhidecard';hb.textContent='Show';"
	     "hl.appendChild(hb);hl.appendChild(document.createTextNode(c.querySelector('.title').textContent+"
	     "' \\u00b7 whole card'));var list=document.getElementById('hiddenList');"
	     "list.insertBefore(hl,list.firstChild);num('hiddenCount',1);c.parentNode.removeChild(c);return;}"
	     "if(el.classList.contains('src')){var h0=el.closest('[data-uuids]');"
	     "send('goto',h0.getAttribute('data-uuids').split(',')[0]);"
	     "var cell=el.parentNode;var w=cell.querySelector('.where');"
	     "if(w){cell.removeChild(w);return;}"
	     "w=document.createElement('div');w.className='where';var sc=h0.getAttribute('data-scenes');"
	     "w.textContent=(sc?'In: '+sc:'Not found in any scene')+"
	     "(document.body.getAttribute('data-live')==='1'?'. You are live or recording, so Tune-Up did not "
	     "switch scenes':'');"
	     "cell.appendChild(w);return;}"
	     "if(!el.classList.contains('hide'))return;"
	     "var holder=el.closest('[data-uuids]');var ids=holder.getAttribute('data-uuids').split(',');"
	     "send('hide',ids.join(','));"
	     "var rows=document.querySelectorAll('.group li[data-uuids], #allTable tr[data-uuids]');"
	     "for(var i=0;i<rows.length;i++){var row=rows[i];var mine=row.getAttribute('data-uuids').split(',');"
	     "var hit=false;for(var j=0;j<mine.length;j++){if(ids.indexOf(mine[j])>=0)hit=true;}"
	     "if(!hit)continue;"
	     "if(row.tagName==='TR'){var li=document.createElement('li');"
	     "li.setAttribute('data-uuids',row.getAttribute('data-uuids'));"
	     "var b=document.createElement('button');b.className='unhide';b.textContent='Show';li.appendChild(b);"
	     "li.appendChild(document.createTextNode(row.getAttribute('data-name')));"
	     "document.getElementById('hiddenList').appendChild(li);num('hiddenCount',1);num('allCount',-1);"
	     "row.parentNode.removeChild(row);}"
	     "else{var card=row.closest('.group');row.parentNode.removeChild(row);refresh(card);}"
	     "}});})();</script>";

	h += "</body></html>";
	return h;
}

static void openInBrowser(const char *path)
{
#ifdef _WIN32
	wchar_t *wide = nullptr;
	os_utf8_to_wcs_ptr(path, 0, &wide);
	if (!wide)
		return;

	/* Opening the .html file directly uses whatever app is set for .html
	 * files, which can be a text editor. Ask Windows for the default web
	 * browser instead and hand it the report as a file URL. */
	std::wstring url = L"file:///";
	for (const wchar_t *c = wide; *c; c++) {
		if (*c == L'\\')
			url += L'/';
		else if (*c == L' ')
			url += L"%20";
		else if (*c == L'#')
			url += L"%23";
		else if (*c == L'%')
			url += L"%25";
		else
			url += *c;
	}

	wchar_t browser[MAX_PATH] = {};
	DWORD size = MAX_PATH;
	const HRESULT found = AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_EXECUTABLE, L"https", L"open", browser, &size);
	if (SUCCEEDED(found) && browser[0]) {
		const std::wstring arg = L"\"" + url + L"\"";
		ShellExecuteW(nullptr, L"open", browser, arg.c_str(), nullptr, SW_SHOWNORMAL);
	} else {
		ShellExecuteW(nullptr, L"open", wide, nullptr, nullptr, SW_SHOWNORMAL);
	}
	bfree(wide);
#else
	UNUSED_PARAMETER(path);
#endif
}

/* ------------------------------------------------------------------ */
/* Tune-Up window                                                      */

static QCef *cef = nullptr;
static QPointer<QDialog> tuneUpWindow;
static QPointer<QCefWidget> tuneUpBrowser;

/* Turns a file path into a file:// address the built-in browser accepts. */
static std::string fileUrl(const std::string &path)
{
	std::string url = !path.empty() && path[0] == '/' ? "file://" : "file:///";
	for (const char c : path) {
		if (c == '\\')
			url += '/';
		else if (c == ' ')
			url += "%20";
		else if (c == '#')
			url += "%23";
		else if (c == '%')
			url += "%25";
		else
			url += c;
	}
	return url;
}

/* ------------------------------------------------------------------ */
/* Hidden sources                                                      */

static void loadHidden()
{
	hiddenUuids.clear();
	hiddenCards.clear();
	char *file = obs_module_config_path("hidden.json");
	if (!file)
		return;
	obs_data_t *data = obs_data_create_from_json_file_safe(file, "bak");
	bfree(file);
	if (!data)
		return;
	obs_data_array_t *cards = obs_data_get_array(data, "cards");
	const size_t cardCount = cards ? obs_data_array_count(cards) : 0;
	for (size_t i = 0; i < cardCount; i++) {
		obs_data_t *item = obs_data_array_item(cards, i);
		const char *key = obs_data_get_string(item, "key");
		if (key && *key)
			hiddenCards.insert(key);
		obs_data_release(item);
	}
	if (cards)
		obs_data_array_release(cards);

	obs_data_array_t *list = obs_data_get_array(data, "hidden");
	const size_t count = list ? obs_data_array_count(list) : 0;
	for (size_t i = 0; i < count; i++) {
		obs_data_t *item = obs_data_array_item(list, i);
		const char *uuid = obs_data_get_string(item, "uuid");
		if (uuid && *uuid)
			hiddenUuids.insert(uuid);
		obs_data_release(item);
	}
	if (list)
		obs_data_array_release(list);
	obs_data_release(data);
}

static void saveHidden()
{
	char *dir = obs_module_config_path("");
	char *file = obs_module_config_path("hidden.json");
	if (!dir || !file) {
		bfree(dir);
		bfree(file);
		return;
	}
	os_mkdirs(dir);

	obs_data_t *data = obs_data_create();
	obs_data_array_t *list = obs_data_array_create();
	for (const std::string &uuid : hiddenUuids) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "uuid", uuid.c_str());
		obs_data_array_push_back(list, item);
		obs_data_release(item);
	}
	obs_data_set_array(data, "hidden", list);

	obs_data_array_t *cards = obs_data_array_create();
	for (const std::string &key : hiddenCards) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "key", key.c_str());
		obs_data_array_push_back(cards, item);
		obs_data_release(item);
	}
	obs_data_set_array(data, "cards", cards);
	obs_data_array_release(cards);
	if (!obs_data_save_json_safe(data, file, "tmp", "bak"))
		obs_log(LOG_ERROR, "could not save the hidden sources list to %s", file);
	obs_data_array_release(list);
	obs_data_release(data);
	bfree(dir);
	bfree(file);
}

static void runSettingsScan(void *);

/* ------------------------------------------------------------------ */
/* Go to a source in OBS                                               */

struct FindItemCtx {
	std::string uuid;
	obs_sceneitem_t *found = nullptr;
};

static bool findItemEnum(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *ctx = static_cast<FindItemCtx *>(param);
	if (obs_sceneitem_is_group(item)) {
		obs_sceneitem_group_enum_items(item, findItemEnum, param);
		return ctx->found == nullptr;
	}
	obs_source_t *source = obs_sceneitem_get_source(item);
	if (source && ctx->uuid == safe(obs_source_get_uuid(source))) {
		ctx->found = item;
		return false;
	}
	return true;
}

static bool deselectEnum(obs_scene_t *, obs_sceneitem_t *item, void *)
{
	if (obs_sceneitem_is_group(item))
		obs_sceneitem_group_enum_items(item, deselectEnum, nullptr);
	obs_sceneitem_select(item, false);
	return true;
}

/* Switches OBS to the first scene (in the order of the Scenes list) that
 * holds the source and selects it there. Does nothing while a stream or
 * recording is running without Studio Mode, since that would change what
 * viewers see. In Studio Mode only the preview changes. */
static void goToSource(const std::string &uuid)
{
	if (uuid.empty() || blocksSceneSwitch())
		return;

	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++) {
		obs_source_t *sceneSource = scenes.sources.array[i];
		obs_scene_t *scene = obs_scene_from_source(sceneSource);
		if (!scene)
			continue;

		FindItemCtx ctx;
		ctx.uuid = uuid;
		obs_scene_enum_items(scene, findItemEnum, &ctx);
		if (!ctx.found)
			continue;

		if (obs_frontend_preview_program_mode_active())
			obs_frontend_set_current_preview_scene(sceneSource);
		else
			obs_frontend_set_current_scene(sceneSource);
		obs_scene_enum_items(scene, deselectEnum, nullptr);
		obs_sceneitem_select(ctx.found, true);
		break;
	}
	obs_frontend_source_list_free(&scenes);
}

/* Messages from the report page: "tuneup|hide|<ids>|<n>" or
 * "tuneup|show|<ids>|<n>", where ids are source ids separated by commas. */
static void onPageMessage(const QString &title)
{
	const QStringList parts = title.split('|');
	if (parts.size() < 3 || parts[0] != "tuneup")
		return;

	const QString command = parts[1];
	const QStringList ids = parts[2].split(',', Qt::SkipEmptyParts);
	if (ids.isEmpty())
		return;

	if (command == "hidecard") {
		hiddenCards.insert(ids[0].toStdString());
		saveHidden();
		return;
	}
	if (command == "showcard") {
		hiddenCards.erase(ids[0].toStdString());
		saveHidden();
		if (tuneUpWindow)
			QTimer::singleShot(0, tuneUpWindow, []() { runSettingsScan(nullptr); });
		return;
	}

	if (command == "goto") {
		goToSource(ids[0].toStdString());
		return;
	}

	if (command == "hide") {
		for (const QString &id : ids)
			hiddenUuids.insert(id.toStdString());
		saveHidden();
		/* The page has already removed the rows itself. */
	} else if (command == "show") {
		for (const QString &id : ids)
			hiddenUuids.erase(id.toStdString());
		saveHidden();
		/* Scan again so the source goes back into its groups. Done
		 * after this message has finished being handled. */
		if (tuneUpWindow)
			QTimer::singleShot(0, tuneUpWindow, []() { runSettingsScan(nullptr); });
	}
}

/* Shows the report in a Tune-Up window inside OBS, using OBS's built-in
 * browser. Returns false when the built-in browser isn't available, so the
 * caller can fall back to the web browser. The browser only exists while
 * the window is open. */
static bool showInWindow(const char *path)
{
	if (!cef)
		cef = obs_browser_init_panel();
	if (!cef)
		return false;
	/* Not started yet (no browser sources or docks in use). Starting it
	 * takes a moment, so use the web browser this time. */
	if (!cef->init_browser())
		return false;

	/* The time on the end makes the browser load the new report instead
	 * of a remembered copy. */
	const std::string url = fileUrl(path) + "?inobs=1&t=" + std::to_string((long long)time(nullptr));

	if (tuneUpWindow && tuneUpBrowser) {
		tuneUpBrowser->setURL(url);
		tuneUpWindow->show();
		tuneUpWindow->raise();
		tuneUpWindow->activateWindow();
		return true;
	}

	QWidget *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
	QDialog *window = new QDialog(mainWindow);
	window->setWindowTitle("Tune-Up");
	window->setAttribute(Qt::WA_DeleteOnClose);
	window->setWindowFlags(window->windowFlags() | Qt::WindowMaximizeButtonHint);
	window->resize(1120, 820);

	QCefWidget *browser = cef->create_widget(window, url);
	if (!browser) {
		delete window;
		return false;
	}

	QVBoxLayout *layout = new QVBoxLayout(window);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(browser);

	/* Close the browser as soon as the window closes so nothing keeps
	 * running in the background. */
	QObject::connect(window, &QDialog::finished, browser, [browser](int) { browser->closeBrowser(); });

	/* Hide and Show clicks in the report arrive as page title changes. */
	TuneUpBridge *bridge = new TuneUpBridge(onPageMessage, window);
	QObject::connect(browser, SIGNAL(titleChanged(const QString &)), bridge, SLOT(onTitleChanged(const QString &)));

	tuneUpWindow = window;
	tuneUpBrowser = browser;
	window->show();
	return true;
}

static void showReport(const char *path)
{
	if (!showInWindow(path))
		openInBrowser(path);
}

static void runSettingsScan(void *)
{
	ScanData data;
	obs_enum_scenes(sceneEnum, &data);
	obs_enum_sources(inputEnum, &data);

	obs_video_info ovi = {};
	const bool haveVideo = obs_get_video_info(&ovi);

	const std::vector<Group> groups = runChecks(data, ovi, haveVideo);
	const std::string report = buildReport(data, groups, ovi, haveVideo);

	char *dir = obs_module_config_path("");
	char *file = obs_module_config_path("report.html");
	if (!dir || !file) {
		obs_log(LOG_ERROR, "could not resolve the report folder");
		bfree(dir);
		bfree(file);
		return;
	}

	os_mkdirs(dir);
	if (os_quick_write_utf8_file(file, report.c_str(), report.size(), false)) {
		obs_log(LOG_INFO, "settings scan: %zu sources, %zu groups, report saved to %s", data.order.size(),
			groups.size(), file);
		showReport(file);
	} else {
		obs_log(LOG_ERROR, "could not write the report to %s", file);
	}

	bfree(dir);
	bfree(file);
}

/* Close the Tune-Up window while OBS is still fully running, so the
 * built-in browser is shut down cleanly before OBS exits. */
static void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_EXIT && tuneUpWindow)
		tuneUpWindow->close();
}

bool obs_module_load(void)
{
	loadHidden();
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	obs_frontend_add_tools_menu_item("Tune-Up", runSettingsScan, nullptr);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s, %s)", PLUGIN_VERSION, DISPLAY_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_log(LOG_INFO, "plugin unloaded");
}
