/*
Tune-Up
Copyright (C) 2026 akaDAD <the.akaDAD@gmail.com>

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

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <map>
#include <string>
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

static const char *DISPLAY_VERSION = "alpha 00.00.02";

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

struct Finding {
	std::string source;
	std::string problem;
	std::string fix;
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

static bool sceneEnum(void *param, obs_source_t *sceneSource)
{
	auto *data = static_cast<ScanData *>(param);
	if (obs_source_is_group(sceneSource))
		return true;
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

static std::vector<Finding> runChecks(const ScanData &data, const obs_video_info &ovi, bool haveVideo)
{
	std::vector<Finding> findings;
	const double canvasFps = haveVideo && ovi.fps_den ? (double)ovi.fps_num / (double)ovi.fps_den : 0.0;

	if (haveVideo && (ovi.base_width != ovi.output_width || ovi.base_height != ovi.output_height)) {
		char buf[256];
		snprintf(buf, sizeof(buf),
			 "Base canvas is %ux%u but output is %ux%u, so every frame is rescaled on the GPU.",
			 ovi.base_width, ovi.base_height, ovi.output_width, ovi.output_height);
		std::string fix = "If you don't need the larger canvas, set Base and Output to the same "
				  "resolution in Settings > Video.";
		if (ovi.scale_type == OBS_SCALE_LANCZOS)
			fix += " The downscale filter is Lanczos, the most expensive one; Bicubic is cheaper.";
		findings.push_back({"OBS video settings", buf, fix});
	}

	/* Duplicates: separate sources of the same type pointing at the same thing. */
	std::map<std::string, std::vector<std::string>> byTarget;
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (s.target.empty())
			continue;
		byTarget[s.id + "|" + s.target].push_back(s.name);
	}
	for (const auto &entry : byTarget) {
		if (entry.second.size() < 2)
			continue;
		const std::string target = entry.first.substr(entry.first.find('|') + 1);
		findings.push_back({joinNames(entry.second),
				    "These are separate sources that all point at the same thing (" + target +
					    "). Each one is loaded on its own.",
				    "If they don't need different settings or filters, keep one and use Add Existing "
				    "to place it in the other scenes."});
	}

	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (!s.hasVideo)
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

		if (inNoScene) {
			findings.push_back({s.name,
					    "Not used in any scene, but it is still loaded (" + s.typeLabel + ").",
					    "Remove it if you no longer need it."});
		} else if (!anyVisible) {
			findings.push_back({s.name, "Hidden in every scene it is in (" + joinNames(scenes) + ").",
					    s.hidden == HiddenSetting::Off
						    ? "It keeps running while hidden. Remove it, or turn on \"" +
							      s.hiddenLabel + "\"."
						    : "Remove it if you no longer need it."});
		}

		if (s.hidden == HiddenSetting::Off && !inNoScene && anyVisible && !inEveryScene) {
			std::string fix = "Turn on \"" + s.hiddenLabel + "\" in the source's properties.";
			if (s.id == "browser_source")
				fix += " The page reloads each time it is shown, so leave it off for alerts "
				       "or anything that must keep running in the background.";
			findings.push_back(
				{s.name,
				 "Keeps running in scenes where it isn't shown (\"" + s.hiddenLabel + "\" is off).",
				 fix});
		}

		const double pixels = (double)s.width * (double)s.height;
		const bool sizedType = s.id == "image_source" || s.id == "ffmpeg_source" || s.id == "browser_source" ||
				       s.id == "dshow_input";
		if (sizedType && pixels > 0.0 && largestDrawn > 0.0 && pixels >= largestDrawn * 4.0) {
			char buf[256];
			snprintf(buf, sizeof(buf), "Source is %ux%u but the largest it is shown is about %.0fx%.0f.",
				 s.width, s.height, largestW, largestH);
			findings.push_back({s.name, buf,
					    "Resize the file, page or camera output closer to the size it is "
					    "shown at."});
		}

		if (s.id == "image_source" && pixels * 4.0 >= 16.0 * 1024.0 * 1024.0) {
			findings.push_back({s.name,
					    "Large image: about " + bytesText((int64_t)(pixels * 4.0)) +
						    " of memory while loaded.",
					    "Use a smaller image if it isn't shown at full size."});
		}

		if (s.id == "slideshow" && s.fileCount > 0) {
			findings.push_back({s.name,
					    "Slide show with " + std::to_string(s.fileCount) + " files (" +
						    bytesText(s.fileBytes) + " on disk).",
					    "Slide shows hold their images in memory. Trim the list or use "
					    "smaller images."});
		}

		if (s.id == "monitor_capture") {
			findings.push_back({s.name, "Display Capture is usually the most expensive capture type.",
					    "Use Game Capture for games, or Window Capture for a single app, "
					    "where they work."});
		}

		if (anyLanczos) {
			findings.push_back({s.name,
					    "Scale filtering is set to Lanczos on this source in at least one scene.",
					    "Right-click the source > Scale Filtering and pick Bicubic or Bilinear "
					    "unless you need the sharper result."});
		}

		if (s.id == "browser_source") {
			if (s.browserCustomFps && canvasFps > 0.0 && (double)s.browserFps > canvasFps + 0.5) {
				char buf[160];
				snprintf(buf, sizeof(buf), "Browser FPS is set to %d but OBS is running at %.0f FPS.",
					 s.browserFps, canvasFps);
				findings.push_back(
					{s.name, buf, "Lower the custom FPS, or turn off custom frame rate."});
			}
			if (haveVideo &&
			    ((uint32_t)s.browserW > ovi.base_width || (uint32_t)s.browserH > ovi.base_height)) {
				char buf[200];
				snprintf(buf, sizeof(buf), "Browser page is %dx%d, larger than the %ux%u canvas.",
					 s.browserW, s.browserH, ovi.base_width, ovi.base_height);
				findings.push_back(
					{s.name, buf, "Set the width and height no larger than it needs to be."});
			}
		}

		size_t enabledFilters = 0;
		for (const FilterInfo &f : s.filters)
			enabledFilters += f.enabled ? 1 : 0;
		if (enabledFilters >= 4) {
			findings.push_back(
				{s.name,
				 std::to_string(enabledFilters) + " filters are enabled. Each one runs on every frame.",
				 "Remove or disable any you don't need."});
		}
	}

	return findings;
}

/* ------------------------------------------------------------------ */
/* Report                                                              */

static std::string buildReport(const ScanData &data, const std::vector<Finding> &findings, const obs_video_info &ovi,
			       bool haveVideo)
{
	std::string h;
	h += "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Tune-Up report</title><style>"
	     "body{font-family:Segoe UI,Arial,sans-serif;background:#16171b;color:#e8e8ea;margin:24px;}"
	     "h1{font-size:22px;margin:0 0 4px}h2{font-size:17px;margin:28px 0 8px}"
	     ".meta{color:#9a9ba3;font-size:13px}"
	     "table{border-collapse:collapse;width:100%;font-size:13px}"
	     "th,td{text-align:left;padding:7px 9px;border-bottom:1px solid #2c2d34;vertical-align:top}"
	     "th{color:#9a9ba3;font-weight:600}"
	     ".off{color:#ff8a4c}.on{color:#7bd389}.dim{color:#9a9ba3}"
	     "</style></head><body>";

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

	h += "<h2>Things to look at (" + std::to_string(findings.size()) + ")</h2>";
	if (findings.empty()) {
		h += "<div class=\"dim\">Nothing flagged by the settings scan.</div>";
	} else {
		h += "<table><tr><th>Source</th><th>What was found</th><th>What to try</th></tr>";
		for (const Finding &f : findings)
			h += "<tr><td>" + html(f.source) + "</td><td>" + html(f.problem) + "</td><td>" + html(f.fix) +
			     "</td></tr>";
		h += "</table>";
	}

	h += "<h2>All sources</h2><table><tr><th>Source</th><th>Type</th><th>Scenes</th>"
	     "<th>Stops when hidden</th><th>Size</th><th>File size</th><th>Est. image memory</th>"
	     "<th>Filters</th></tr>";
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		const std::vector<std::string> scenes = scenesOf(s);

		h += "<tr><td>" + html(s.name) + "</td><td>" + html(s.typeLabel) + "</td><td>";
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
	h += "</table></body></html>";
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

static void runSettingsScan(void *)
{
	ScanData data;
	obs_enum_scenes(sceneEnum, &data);
	obs_enum_sources(inputEnum, &data);

	obs_video_info ovi = {};
	const bool haveVideo = obs_get_video_info(&ovi);

	const std::vector<Finding> findings = runChecks(data, ovi, haveVideo);
	const std::string report = buildReport(data, findings, ovi, haveVideo);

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
		obs_log(LOG_INFO, "settings scan: %zu sources, %zu findings, report saved to %s", data.order.size(),
			findings.size(), file);
		openInBrowser(file);
	} else {
		obs_log(LOG_ERROR, "could not write the report to %s", file);
	}

	bfree(dir);
	bfree(file);
}

bool obs_module_load(void)
{
	obs_frontend_add_tools_menu_item("Tune-Up: Run Settings Scan", runSettingsScan, nullptr);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s, %s)", PLUGIN_VERSION, DISPLAY_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_log(LOG_INFO, "plugin unloaded");
}
