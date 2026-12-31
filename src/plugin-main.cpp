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
#include <util/config-file.h>

/* Per-source draw times come from OBS's source profiler, which older OBS
 * versions don't have. Without it the test runs but skips those. */
#if defined(__has_include) && __has_include(<util/source-profiler.h>)
#include <util/source-profiler.h>
#define TUNEUP_SOURCE_PROFILER 1
#endif
#if defined(_WIN32) && !defined(TUNEUP_SOURCE_PROFILER)
#error "The Windows build needs util/source-profiler.h"
#endif
#include <plugin-support.h>

#include "browser-panel.hpp"
#include "tuneup-bridge.hpp"

#include <QApplication>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <fstream>
#include <iterator>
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
#include <tlhelp32.h>
#include <powrprof.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <dxgi.h>
#include <psapi.h>
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "powrprof.lib")
#pragma comment(lib, "pdh.lib")
#pragma comment(lib, "dxgi.lib")
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

static const char *DISPLAY_VERSION = "beta 00.07.00";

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

/* Sources and whole cards the streamer has marked "Keep as is": things they
 * won't change. They are left out of the suggestions, still count in the
 * test results, and are listed in Settings. Saved with the hidden lists. */
static std::set<std::string> keptUuids;
static std::set<std::string> keptCards;

/* True when every source in a comma-separated list of ids is kept. */
static bool allKept(const std::string &uuids)
{
	if (uuids.empty())
		return false;
	size_t start = 0;
	while (start <= uuids.size()) {
		size_t end = uuids.find(',', start);
		if (end == std::string::npos)
			end = uuids.size();
		if (end > start && keptUuids.count(uuids.substr(start, end - start)) == 0)
			return false;
		start = end + 1;
	}
	return true;
}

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
	{"hw_encoder", 0, "low", "OBS is encoding the stream with the CPU", "OBS is encoding the stream with the CPU",
	 "This PC's graphics card has its own video encoder. Choosing it in OBS Settings > Output (NVENC, AMF or "
	 "QuickSync) takes the encoding work off the CPU."},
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
	{"battery", 13, "medium", "This PC is running on battery", "This PC is running on battery",
	 "Plug the PC in before you stream. On battery, Windows holds the processor and graphics card back to save "
	 "power."},
	{"power_saver", 13, "low", "Windows is using the Power saver plan", "Windows is using the Power saver plan",
	 "Switch to Balanced or a performance plan before you stream: Control Panel > Power Options."},
	{"usb_suspend", 13, "low", "Windows can power down USB devices to save energy",
	 "Windows can power down USB devices to save energy",
	 "Nothing to change if your cameras and capture cards behave. If one freezes, drops out or goes black, turn "
	 "this off: Control Panel > Power Options > Change plan settings > Change advanced power settings > USB "
	 "settings > USB selective suspend setting > Disabled."},
	{"game_dvr", 13, "low", "Windows is set to record games in the background",
	 "Windows is set to record games in the background",
	 "Turn it off in Windows Settings > Gaming > Captures (\"Record what happened\" or \"Record in the background "
	 "while I'm playing a game\"). OBS recommends this."},
	{"game_mode", 13, "low", "Game Mode is turned off in Windows", "Game Mode is turned off in Windows",
	 "Turn it on in Windows Settings > Gaming > Game Mode. OBS recommends leaving it on with current versions of "
	 "Windows."},
	{"not_admin", 13, "low", "OBS is not running as administrator", "OBS is not running as administrator",
	 "If a game ever makes OBS miss frames, run OBS as administrator: right-click the OBS shortcut > Properties > "
	 "Compatibility > Run this program as an administrator."},
	{"hags", 13, "info", "Hardware-accelerated GPU scheduling is turned on",
	 "Hardware-accelerated GPU scheduling is turned on",
	 "Nothing to change unless OBS is having trouble. If you get rendering lag or encoder errors, turn it off as "
	 "a test in Windows Settings > System > Display > Graphics, then restart the PC."},
	{"uptime", 13, "low", "This PC hasn't had a fresh start in a while",
	 "This PC hasn't had a fresh start in a while",
	 "The longer Windows runs, the more leftovers build up in memory and in drivers. Before a stream, use "
	 "Restart from the Start menu. Restart always gives a fresh start; Shut down may not."},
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

/* What this PC is made of. Used to suggest how OBS should be set up, and
 * shown in Settings. Tune-Up never suggests changing the hardware. */
struct Hardware {
	bool known = false;
	std::string cpu;
	int cores = 0;
	int threads = 0;
	double ramBytes = 0.0;
	std::string gpu;
	double vramBytes = 0.0;
};

static const Hardware &readHardware()
{
	static Hardware h;
	if (h.known)
		return h;
	h.cores = os_get_physical_cores();
	h.threads = os_get_logical_cores();
	h.ramBytes = (double)os_get_sys_total_size();
#ifdef _WIN32
	wchar_t name[256] = {};
	DWORD size = sizeof(name) - sizeof(wchar_t);
	if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
			 L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &size) == ERROR_SUCCESS) {
		char *utf8 = nullptr;
		os_wcs_to_utf8_ptr(name, 0, &utf8);
		if (utf8) {
			h.cpu = utf8;
			bfree(utf8);
		}
	}

	/* The graphics card with the most memory of its own. */
	IDXGIFactory1 *factory = nullptr;
	if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) && factory) {
		IDXGIAdapter1 *adapter = nullptr;
		for (UINT i = 0; i < 16 && factory->EnumAdapters1(i, &adapter) == S_OK; i++) {
			DXGI_ADAPTER_DESC1 desc = {};
			if (adapter && SUCCEEDED(adapter->GetDesc1(&desc)) &&
			    (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
			    (h.gpu.empty() || (double)desc.DedicatedVideoMemory > h.vramBytes)) {
				char *utf8 = nullptr;
				os_wcs_to_utf8_ptr(desc.Description, 0, &utf8);
				if (utf8) {
					h.gpu = utf8;
					bfree(utf8);
				}
				h.vramBytes = (double)desc.DedicatedVideoMemory;
			}
			if (adapter)
				adapter->Release();
			adapter = nullptr;
		}
		factory->Release();
	}
#endif
	while (!h.cpu.empty() && h.cpu.back() == ' ')
		h.cpu.pop_back();
	h.known = true;
	return h;
}

/* The encoder OBS is set to stream with, from the current profile. */
static std::string streamEncoderName()
{
	config_t *config = obs_frontend_get_profile_config();
	if (!config)
		return "";
	const std::string mode = safe(config_get_string(config, "Output", "Mode"));
	return mode == "Advanced" ? safe(config_get_string(config, "AdvOut", "Encoder"))
				  : safe(config_get_string(config, "SimpleOutput", "StreamEncoder"));
}

/* The Windows settings Tune-Up looks at. Each one is only reported when it
 * is in the state that can cause trouble for a stream. */
struct WindowsState {
	bool known = false;  /* false where none of this can be read */
	uint64_t uptime = 0; /* seconds since Windows last started fresh */
	bool fastStartup = false;
	bool gameModeOff = false;
	bool backgroundRecording = false;
	bool gpuScheduling = false;
	bool notAdmin = false;
	bool onBattery = false;
	bool powerSaver = false;
	bool usbSuspend = false; /* Windows may power down idle USB devices */
};

#ifdef _WIN32
static bool readSetting(HKEY root, const wchar_t *path, const wchar_t *name, DWORD &value)
{
	DWORD size = sizeof(value);
	return RegGetValueW(root, path, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS;
}
#endif

static WindowsState readWindowsState()
{
	WindowsState w;
#ifdef _WIN32
	w.known = true;
	DWORD value = 0;

	/* With Fast Startup, Shut down saves Windows to disk and loads it
	 * back, so this keeps counting; only Restart resets it. */
	w.uptime = GetTickCount64() / 1000;
	if (readSetting(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
			L"HiberbootEnabled", value))
		w.fastStartup = value != 0;

	/* Game Mode is on unless it has been switched off. */
	if (readSetting(HKEY_CURRENT_USER, L"Software\\Microsoft\\GameBar", L"AutoGameModeEnabled", value))
		w.gameModeOff = value == 0;

	if (readSetting(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
			L"HistoricalCaptureEnabled", value))
		w.backgroundRecording = value != 0;

	if (readSetting(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers", L"HwSchMode",
			value))
		w.gpuScheduling = value == 2;

	HANDLE token = nullptr;
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		TOKEN_ELEVATION elevation = {};
		DWORD length = 0;
		if (GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length))
			w.notAdmin = elevation.TokenIsElevated == 0;
		CloseHandle(token);
	}

	SYSTEM_POWER_STATUS power = {};
	if (GetSystemPowerStatus(&power))
		w.onBattery = power.ACLineStatus == 0;

	/* The built-in Power saver plan. */
	static const GUID POWER_SAVER = {0xa1841308, 0x3541, 0x4fab, {0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a}};
	GUID *scheme = nullptr;
	if (PowerGetActiveScheme(nullptr, &scheme) == ERROR_SUCCESS && scheme) {
		w.powerSaver = memcmp(scheme, &POWER_SAVER, sizeof(GUID)) == 0;

		/* "USB selective suspend setting" in the plan's advanced
		 * settings, for the power source in use right now. */
		static const GUID USB_SETTINGS = {0x2a737441,
						  0x1930,
						  0x4402,
						  {0x8d, 0x77, 0xb2, 0xbe, 0xbb, 0xa3, 0x08, 0xa3}};
		static const GUID USB_SUSPEND = {0x48e6b7a6,
						 0x50f5,
						 0x4782,
						 {0xa5, 0xd4, 0x53, 0xbb, 0x8f, 0x07, 0xe2, 0x26}};
		DWORD suspend = 0;
		const DWORD read =
			w.onBattery ? PowerReadDCValueIndex(nullptr, scheme, &USB_SETTINGS, &USB_SUSPEND, &suspend)
				    : PowerReadACValueIndex(nullptr, scheme, &USB_SETTINGS, &USB_SUSPEND, &suspend);
		if (read == ERROR_SUCCESS)
			w.usbSuspend = suspend != 0;
		LocalFree(scheme);
	}
#endif
	return w;
}

/* The longer explanation behind each Windows card, shown under Details. */
struct SettingDetails {
	const char *key;
	const char *does;
	const char *helps;
	const char *hurts;
};

static const SettingDetails SETTING_DETAILS[] = {
	{"uptime",
	 "This is how long Windows has been running since its last clean start. Fast Startup is a Windows setting "
	 "that is on by default. With it on, Shut down signs you out and then saves the core of Windows and its "
	 "drivers to disk instead of closing them, and the next power-on loads that saved copy back.",
	 "The PC starts faster, mostly on older hard drives. On a fast SSD the difference is small.",
	 "Windows and its drivers never get a clean start, so memory leaks, stuck drivers and half-finished updates "
	 "carry over from day to day. For a streamer that can show up as cameras, capture cards or audio devices "
	 "misbehaving, or performance that slowly gets worse. Restart always does a full clean start. To turn Fast "
	 "Startup off: Control Panel > Power Options > Choose what the power buttons do > Turn on fast startup."},
	{"battery",
	 "On battery, Windows and the PC's own firmware lower the power the processor and graphics card are allowed "
	 "to use, so the battery lasts longer.",
	 "Longer battery life and less heat, which is what you want away from a desk.",
	 "Encoding and drawing a stream need steady performance. On battery OBS can skip or miss frames even when CPU "
	 "and GPU usage look low, because the parts are being held back."},
	{"power_saver",
	 "A power plan tells Windows how hard it may run the processor. Power saver keeps it slow to save energy.",
	 "Less power use, heat and fan noise when the PC is doing light work.",
	 "The processor is slow to speed up when a scene gets busy, which can cause encoder lag and skipped frames. "
	 "Balanced is enough for most PCs."},
	{"usb_suspend",
	 "USB selective suspend lets Windows cut power to a single USB device when it looks idle, while the rest of "
	 "the PC stays on. It is on by default.",
	 "It saves a little power, which matters most on a laptop running on battery.",
	 "Windows doesn't always judge idle correctly. A webcam or capture card that isn't on screen at the moment "
	 "can be put to sleep and then be slow to wake, freeze, show black, or disconnect and reconnect. On a desktop "
	 "that is always plugged in, turning it off costs almost nothing."},
	{"game_dvr",
	 "Windows can keep recording your game in the background so you can save the last few minutes afterwards. "
	 "It is part of Xbox Game Bar.",
	 "Handy for saving a clip when you aren't streaming. OBS has its own Replay Buffer that does the same job.",
	 "It runs a second video encoder the whole time you play. That uses the graphics card and the disk, and it "
	 "can take an encoder session that OBS needs when you stream with NVENC."},
	{"game_mode",
	 "Game Mode tells Windows to favor the game you're playing. It holds back background work such as Windows "
	 "Update and gives the game priority.",
	 "On current Windows it works alongside OBS and keeps background jobs from interrupting a game mid-stream.",
	 "In its first versions it starved OBS of the graphics card, which is why older guides say to turn it off. "
	 "If a game uses nearly all of the graphics card, OBS can still fall behind with Game Mode on. Capping the "
	 "game's frame rate fixes that better than turning Game Mode off."},
	{"not_admin",
	 "Windows shares the graphics card between every program. When OBS runs as administrator, it can ask "
	 "Windows to reserve some of the graphics card for itself.",
	 "Running as administrator keeps OBS drawing every frame when a game is using nearly all of the graphics "
	 "card, which is the most common cause of rendering lag.",
	 "As administrator, you can't drag files into OBS from programs that aren't also running as administrator, "
	 "and some tools that control OBS may need to run as administrator too. If OBS never misses frames, you "
	 "don't need it."},
	{"hags",
	 "Hardware-accelerated GPU scheduling lets the graphics card manage its own queue of work instead of "
	 "Windows doing it on the processor.",
	 "It can lower delay slightly in games, and frame generation features need it turned on.",
	 "OBS's own help pages say it may cause performance problems and encoder failures with OBS. Results differ "
	 "from PC to PC, so only change it if you have a problem: turn it off, restart, and run a test again to "
	 "compare."},
};

static const SettingDetails *detailsFor(const char *key)
{
	for (const SettingDetails &d : SETTING_DETAILS) {
		if (strcmp(d.key, key) == 0)
			return &d;
	}
	return nullptr;
}

/* A PC that has run this long without a fresh start gets a card. */
static const uint64_t UPTIME_FLAG_SECONDS = 3 * 24 * 60 * 60;

static std::vector<Group> runChecks(const ScanData &data, const obs_video_info &ovi, bool haveVideo)
{
	std::map<std::string, Group> found;
	auto add = [&found](const char *key, const std::string &name, const std::string &detail,
			    const std::string &uuids) {
		/* Kept as is: the streamer won't change it, so don't suggest it. */
		if (keptCards.count(key) > 0 || allKept(uuids))
			return;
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

	/* Software encoding on a PC whose graphics card can do it instead. */
	const Hardware &pc = readHardware();
	const std::string encoder = lower(streamEncoderName());
	const std::string card = lower(pc.gpu);
	const bool cardEncodes = card.find("nvidia") != std::string::npos ||
				 card.find("geforce") != std::string::npos ||
				 card.find("radeon") != std::string::npos || card.find("amd") != std::string::npos ||
				 card.find("intel") != std::string::npos;
	if (encoder.find("x264") != std::string::npos && cardEncodes)
		add("hw_encoder", "OBS output settings", "Encoder: x264. Graphics card: " + pc.gpu, "");

	const WindowsState win = readWindowsState();
	if (win.known) {
		if (win.uptime >= UPTIME_FLAG_SECONDS) {
			const unsigned long long days = win.uptime / 86400;
			const unsigned long long hours = (win.uptime % 86400) / 3600;
			snprintf(buf, sizeof(buf), "Running for %llu days, %llu %s%s", days, hours,
				 hours == 1 ? "hour" : "hours",
				 win.fastStartup ? ". Fast Startup is turned on, so shutting down each night does not "
						   "reset this. Only Restart does"
						 : "");
			add("uptime", "Windows", buf, "");
		}
		if (win.onBattery)
			add("battery", "Windows", "Not plugged in right now", "");
		if (win.powerSaver)
			add("power_saver", "Windows", "Power plan: Power saver", "");
		if (win.usbSuspend) {
			/* Only worth a card when there is a camera or capture card
			 * in this scene collection. */
			size_t devices = 0;
			for (obs_source_t *key : data.order) {
				if (data.sources.at(key).id == "dshow_input")
					devices++;
			}
			if (devices > 0) {
				snprintf(
					buf, sizeof(buf),
					"USB selective suspend is turned on, and this scene collection has %zu camera or "
					"capture card %s",
					devices, devices == 1 ? "source" : "sources");
				add("usb_suspend", "Windows", buf, "");
			}
		}
		if (win.backgroundRecording)
			add("game_dvr", "Windows", "Background recording is turned on", "");
		if (win.gameModeOff)
			add("game_mode", "Windows", "Game Mode: Off", "");
		if (win.notAdmin)
			add("not_admin", "OBS", "Started without administrator rights", "");
		if (win.gpuScheduling)
			add("hags", "Windows", "Turned on, which is the default on many PCs", "");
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
/* Test results                                                        */

/* What one source cost to draw in one scene, averaged over the scene. */
struct SourceCost {
	std::string name;
	std::string type;
	double cpuMs = 0.0; /* running totals while measuring, averages once the scene is done */
	double gpuMs = 0.0;
	int samples = 0;
};

struct SceneResult {
	std::string name;
	std::string uuid;
	int samples = 0;
	double obsCpu = 0.0; /* OBS's share of the whole CPU, percent */
	double pcCpu = 0.0;  /* everything on the PC, percent */
	double pcCpuPeak = 0.0;
	double browserCpu = 0.0;
	double ramUsed = 0.0; /* percent of the PC's memory in use */
	double obsMemory = 0.0;
	double browserMemory = 0.0;
	double fps = 0.0;
	double frameMs = 0.0;
	double gpu = 0.0; /* graphics card, percent */
	double gpuPeak = 0.0;
	double gpuEncode = 0.0; /* the card's video encoder, percent */
	double vramUsed = 0.0;  /* bytes of graphics memory in use */
	bool haveGpu = false;
	bool havePc = false;      /* PC-wide CPU could be read */
	bool haveBrowser = false; /* browser helper programs could be read */
	uint32_t frames = 0;
	uint32_t missed = 0;
	/* Live tests only: the encoder and the stream. */
	uint32_t encoderFrames = 0;
	uint32_t skipped = 0;
	int streamFrames = 0;
	int dropped = 0;
	double mbps = 0.0;
	std::map<std::string, SourceCost> sources; /* by source id */
};

/* What one browser source costs on its own, from the one-at-a-time pass. */
struct BrowserCost {
	std::string name;
	std::string uuids;   /* every source that loads this same page */
	double cpu = 0.0;    /* percent of the whole CPU */
	double memory = 0.0; /* bytes */
};

struct TestResult {
	std::vector<BrowserCost> browsers;
	bool browsersMeasured = false;
	bool valid = false;
	bool stopped = false;
	bool live = false;
	size_t skippedEmpty = 0;
	std::string when;
	int secondsPerScene = 0;
	size_t scenesPlanned = 0;
	double targetFps = 0.0;
	std::vector<SceneResult> scenes;
};

/* Every saved test run, oldest first. Saved in runs.json. */
static obs_data_array_t *savedRuns = nullptr;
static const size_t MAX_SAVED_RUNS = 20;

/* Seconds measured in each scene, and the speed test results the streamer
 * typed in. Saved in settings.json. */
static int testSeconds = 30;
static double speedDown = 0.0;
static double speedUp = 0.0;

/* Sharing results with akaDAD. Nothing is sent unless the streamer says yes
 * in the window shown before their first test. The address results go to is
 * set when the plug-in is built and is not in the source. Without it, the
 * sharing parts never show. Saved in settings.json. */
#ifndef TUNEUP_RESULTS_URL
#define TUNEUP_RESULTS_URL ""
#endif
static bool shareAsked = false;
static bool shareOn = false;
/* A random id made when sharing is turned on, so runs from the same PC can
 * be told apart from another PC's. It is not tied to any account. */
static std::string shareId;

static std::string resultsUrl()
{
	const std::string url = TUNEUP_RESULTS_URL;
	return url.rfind("https://script.google.com/", 0) == 0 ? url : std::string();
}

/* Seconds to wait after switching to a scene before measuring it, so the
 * transition and sources that are just starting don't count. */
static const int SETTLE_SECONDS = 3;

static std::string num(double value, int decimals)
{
	char buf[48];
	snprintf(buf, sizeof(buf), "%.*f", decimals, value);
	return buf;
}

/* Date and time as shown in the report, such as 12.26.26 9:15am. */
static std::string stampText()
{
	const time_t now = time(nullptr);
	struct tm *local = localtime(&now);
	if (!local)
		return "";
	int hour = local->tm_hour % 12;
	if (hour == 0)
		hour = 12;
	char buf[64];
	snprintf(buf, sizeof(buf), "%02d.%02d.%02d %d:%02d%s", local->tm_mon + 1, local->tm_mday, local->tm_year % 100,
		 hour, local->tm_min, local->tm_hour < 12 ? "am" : "pm");
	return buf;
}

/* ------------------------------------------------------------------ */
/* Report                                                              */

/* True when changing the scene would change a running stream or recording. */
static bool blocksSceneSwitch()
{
	const bool busy = obs_frontend_streaming_active() || obs_frontend_recording_active();
	return busy && !obs_frontend_preview_program_mode_active();
}

/* Reads one of the files that ship in the plug-in's data folder. */
static std::string readModuleFile(const char *name)
{
	std::string out;
	char *path = obs_module_file(name);
	if (!path)
		return out;
	char *text = os_quick_read_utf8_file(path);
	if (text) {
		out = text;
		bfree(text);
	}
	bfree(path);
	return out;
}

/* akaDAD's picture for the sharing window, as text the page can show. Empty
 * when the picture isn't in the data folder. */
static std::string readPicture()
{
	static const char *names[] = {"akadad.png", "akadad.jpg"};
	static const char *kinds[] = {"image/png", "image/jpeg"};
	static const char *digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	for (size_t n = 0; n < 2; n++) {
		char *path = obs_module_file(names[n]);
		if (!path)
			continue;
		std::ifstream file(path, std::ios::binary);
		bfree(path);
		if (!file)
			continue;
		const std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if (bytes.empty() || bytes.size() > 600000)
			continue;
		std::string out = std::string("data:") + kinds[n] + ";base64,";
		out.reserve(out.size() + bytes.size() * 4 / 3 + 4);
		for (size_t i = 0; i < bytes.size(); i += 3) {
			const unsigned a = (unsigned char)bytes[i];
			const unsigned b = i + 1 < bytes.size() ? (unsigned char)bytes[i + 1] : 0;
			const unsigned c = i + 2 < bytes.size() ? (unsigned char)bytes[i + 2] : 0;
			const unsigned v = (a << 16) | (b << 8) | c;
			out += digits[(v >> 18) & 63];
			out += digits[(v >> 12) & 63];
			out += i + 1 < bytes.size() ? digits[(v >> 6) & 63] : '=';
			out += i + 2 < bytes.size() ? digits[v & 63] : '=';
		}
		return out;
	}
	return "";
}

static std::string buildReport(const ScanData &data, const std::vector<Group> &groups, const obs_video_info &ovi,
			       bool haveVideo, const std::string &pageJson)
{
	const std::string pageCss = readModuleFile("report.css");
	const std::string pageScript = readModuleFile("report.js");
	if (pageCss.empty() || pageScript.empty())
		obs_log(LOG_WARNING, "report.css or report.js is missing from the plug-in's data folder");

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
	     ".where{color:#8c95a3;font-size:12.5px;margin-top:2px}";
	h += pageCss;
	h += "</style></head><body data-live=\"";
	/* Switching scenes would change what viewers see, so the report says
	 * so instead when a stream or recording is running without Studio Mode. */
	h += blocksSceneSwitch() ? "1" : "0";
	h += "\">";

	h += "<div class=\"head\"><div><h1>Tune-Up report</h1><div class=\"meta\">" + std::string(DISPLAY_VERSION) +
	     " &middot; " + html(stampText()) + "</div>";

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
	h += "</div><button id=\"gear\" title=\"Settings\">&#9881;</button></div><div id=\"tu-settings\"></div>";

	/* Two columns. The parts with a tu- id are filled in by report.js. */
	h += "<div class=\"cols\"><div id=\"left\"><div id=\"tu-test\"></div><div id=\"tu-verdict\"></div>";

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

	h += "<h2>Things to look at</h2><div id=\"tu-suggest\"></div>";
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
		     "</div><div class=\"right\"><button class=\"keepcard\" title=\"I won't change this. Leave it out "
		     "of the suggestions.\">Keep</button><button class=\"hidecard\">Hide</button><div class=\"tag t-" +
		     sev + "\">" + (sev == "info" ? "FYI" : html(sev)) + "</div></div></div>";
		h += "<div class=\"advice\">" + html(g.def->advice) + "</div>";

		std::string list = "<ul>";
		for (const GroupItem &item : g.items) {
			list += "<li data-uuids=\"" + html(item.uuids) + "\" data-name=\"" + html(item.name) +
				"\" data-scenes=\"" + html(scenesFor(item.uuids)) + "\">";
			if (!item.uuids.empty())
				list += "<button class=\"hide\">Hide</button><button class=\"keep\" title=\"I won't "
					"change this. Leave it out of the suggestions.\">Keep</button><a class=\"src\">" +
					html(item.name) + "</a>";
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

		/* Windows cards carry a longer explanation, closed until asked for. */
		const SettingDetails *more = detailsFor(g.def->key);
		if (more)
			h += "<details class=\"more\"><summary>Details</summary><div class=\"dtext\"><p><b>What it "
			     "does.</b> " +
			     html(more->does) + "</p><p><b>How it can help.</b> " + html(more->helps) +
			     "</p><p><b>How it can hurt.</b> " + html(more->hurts) + "</p></div></details>";
		h += "</div>";
	}

	size_t hiddenCount = 0;
	for (obs_source_t *key : data.order) {
		if (isHidden(data.sources.at(key)))
			hiddenCount++;
	}

	h += "</div><div id=\"right\"><div id=\"tu-changes\"></div><div id=\"tu-charts\"></div></div></div>"
	     "<div id=\"tu-last\"></div>";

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
	     "</b>)<span class=\"dim\" id=\"hiddenImpact\"></span>"
	     "</summary><div class=\"advice\">Hidden cards and sources are left out of the report. Show puts "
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
	     "window.tuSend=send;"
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

	/* The test parts of the page: their data, then the script that draws
	 * them. */
	h += "<div id=\"tu-modal\"></div><script>window.TU=" + pageJson + ";</script><script>" + pageScript +
	     "</script>";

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
	keptUuids.clear();
	keptCards.clear();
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

	obs_data_array_t *kept = obs_data_get_array(data, "kept");
	const size_t keptCount = kept ? obs_data_array_count(kept) : 0;
	for (size_t i = 0; i < keptCount; i++) {
		obs_data_t *item = obs_data_array_item(kept, i);
		const char *uuid = obs_data_get_string(item, "uuid");
		const char *key = obs_data_get_string(item, "key");
		if (uuid && *uuid)
			keptUuids.insert(uuid);
		if (key && *key)
			keptCards.insert(key);
		obs_data_release(item);
	}
	if (kept)
		obs_data_array_release(kept);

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

	/* Kept sources and kept cards share one list. */
	obs_data_array_t *kept = obs_data_array_create();
	for (const std::string &uuid : keptUuids) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "uuid", uuid.c_str());
		obs_data_array_push_back(kept, item);
		obs_data_release(item);
	}
	for (const std::string &key : keptCards) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "key", key.c_str());
		obs_data_array_push_back(kept, item);
		obs_data_release(item);
	}
	obs_data_set_array(data, "kept", kept);
	obs_data_array_release(kept);
	if (!obs_data_save_json_safe(data, file, "tmp", "bak"))
		obs_log(LOG_ERROR, "could not save the hidden sources list to %s", file);
	obs_data_array_release(list);
	obs_data_release(data);
	bfree(dir);
	bfree(file);
}

/* ------------------------------------------------------------------ */
/* Saved settings and test runs                                        */

static void loadState()
{
	char *file = obs_module_config_path("settings.json");
	if (file) {
		obs_data_t *data = obs_data_create_from_json_file_safe(file, "bak");
		if (data) {
			const int seconds = (int)obs_data_get_int(data, "test_seconds");
			if (seconds == 15 || seconds == 30 || seconds == 60 || seconds == 120)
				testSeconds = seconds;
			speedDown = obs_data_get_double(data, "speed_down");
			speedUp = obs_data_get_double(data, "speed_up");
			shareAsked = obs_data_get_bool(data, "share_asked");
			shareOn = obs_data_get_bool(data, "share_on");
			shareId = obs_data_get_string(data, "share_id");
			obs_data_release(data);
		}
		bfree(file);
	}

	file = obs_module_config_path("runs.json");
	if (file) {
		obs_data_t *data = obs_data_create_from_json_file_safe(file, "bak");
		if (data) {
			savedRuns = obs_data_get_array(data, "runs");
			obs_data_release(data);
		}
		bfree(file);
	}
	if (!savedRuns)
		savedRuns = obs_data_array_create();
}

static void saveJson(obs_data_t *data, const char *name)
{
	char *dir = obs_module_config_path("");
	char *file = obs_module_config_path(name);
	if (dir && file) {
		os_mkdirs(dir);
		if (!obs_data_save_json_safe(data, file, "tmp", "bak"))
			obs_log(LOG_ERROR, "could not save %s", file);
	}
	bfree(dir);
	bfree(file);
}

static void saveSettings()
{
	obs_data_t *data = obs_data_create();
	obs_data_set_int(data, "test_seconds", testSeconds);
	obs_data_set_double(data, "speed_down", speedDown);
	obs_data_set_double(data, "speed_up", speedUp);
	obs_data_set_bool(data, "share_asked", shareAsked);
	obs_data_set_bool(data, "share_on", shareOn);
	obs_data_set_string(data, "share_id", shareId.c_str());
	saveJson(data, "settings.json");
	obs_data_release(data);
}

static void saveRuns()
{
	obs_data_t *data = obs_data_create();
	obs_data_set_array(data, "runs", savedRuns);
	saveJson(data, "runs.json");
	obs_data_release(data);
}

static bool countItemEnum(obs_scene_t *, obs_sceneitem_t *, void *param)
{
	(*static_cast<size_t *>(param))++;
	return true;
}

/* True when a scene has nothing in it. Looked at twice to be sure. */
static bool sceneIsEmpty(obs_source_t *sceneSource)
{
	obs_scene_t *scene = obs_scene_from_source(sceneSource);
	if (!scene)
		return true;
	for (int pass = 0; pass < 2; pass++) {
		size_t count = 0;
		obs_scene_enum_items(scene, countItemEnum, &count);
		if (count > 0)
			return false;
	}
	return true;
}

static const char *scaleName(enum obs_scale_type type)
{
	switch (type) {
	case OBS_SCALE_POINT:
		return "Point";
	case OBS_SCALE_BILINEAR:
		return "Bilinear";
	case OBS_SCALE_BICUBIC:
		return "Bicubic";
	case OBS_SCALE_LANCZOS:
		return "Lanczos";
	case OBS_SCALE_AREA:
		return "Area";
	default:
		return "";
	}
}

/* The settings a test ran with, so the next run can list what changed. */
static obs_data_t *buildSnapshot(const ScanData &data)
{
	obs_data_t *snap = obs_data_create();
	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi)) {
		obs_data_set_string(snap, "canvas",
				    (std::to_string(ovi.base_width) + "x" + std::to_string(ovi.base_height)).c_str());
		obs_data_set_string(
			snap, "output",
			(std::to_string(ovi.output_width) + "x" + std::to_string(ovi.output_height)).c_str());
		obs_data_set_string(snap, "fps",
				    num(ovi.fps_den ? (double)ovi.fps_num / (double)ovi.fps_den : 0.0, 0).c_str());
		obs_data_set_string(snap, "scale", scaleName(ovi.scale_type));
	}

	obs_output_t *output = obs_frontend_get_streaming_output();
	if (output) {
		obs_encoder_t *encoder = obs_output_get_video_encoder(output);
		if (encoder) {
			const char *display = obs_encoder_get_display_name(obs_encoder_get_id(encoder));
			obs_data_set_string(snap, "encoder", display ? display : obs_encoder_get_id(encoder));
		}
		obs_output_release(output);
	}

	obs_data_array_t *list = obs_data_array_create();
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (s.uuid.empty())
			continue;
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "id", s.uuid.c_str());
		obs_data_set_string(item, "n", s.name.c_str());
		obs_data_set_int(item, "h", s.hidden == HiddenSetting::On ? 1 : s.hidden == HiddenSetting::Off ? 2 : 0);
		obs_data_set_string(item, "hl", s.hiddenLabel.c_str());
		obs_data_set_int(item, "w", s.width);
		obs_data_set_int(item, "ht", s.height);
		obs_data_set_int(item, "fb", s.fileBytes);
		obs_data_set_int(item, "sc", (long long)scenesOf(s).size());
		obs_data_array_t *filters = obs_data_array_create();
		for (const FilterInfo &f : s.filters) {
			obs_data_t *filter = obs_data_create();
			obs_data_set_string(filter, "n", f.name.c_str());
			obs_data_set_bool(filter, "on", f.enabled);
			obs_data_array_push_back(filters, filter);
			obs_data_release(filter);
		}
		obs_data_set_array(item, "f", filters);
		obs_data_array_release(filters);
		obs_data_array_push_back(list, item);
		obs_data_release(item);
	}
	obs_data_set_array(snap, "src", list);
	obs_data_array_release(list);
	return snap;
}

/* Adds a finished test to the saved runs. */
static void saveRun(const TestResult &t, obs_data_t *snapshot)
{
	long long number = 1;
	const size_t have = obs_data_array_count(savedRuns);
	if (have > 0) {
		obs_data_t *last = obs_data_array_item(savedRuns, have - 1);
		number = obs_data_get_int(last, "n") + 1;
		obs_data_release(last);
	}

	obs_data_t *run = obs_data_create();
	obs_data_set_int(run, "n", number);
	obs_data_set_string(run, "when", t.when.c_str());
	obs_data_set_bool(run, "live", t.live);
	obs_data_set_bool(run, "stopped", t.stopped);
	obs_data_set_int(run, "seconds", t.secondsPerScene);
	obs_data_set_int(run, "planned", (long long)t.scenesPlanned);
	obs_data_set_int(run, "skippedEmpty", (long long)t.skippedEmpty);
	obs_data_set_double(run, "fps", t.targetFps);
	obs_data_set_double(run, "ramTotal", (double)os_get_sys_total_size());
	obs_data_set_double(run, "vramTotal", readHardware().vramBytes);
	obs_data_set_bool(run, "browsersMeasured", t.browsersMeasured);
	/* Only runs made while sharing is on are ever sent. */
	obs_data_set_bool(run, "share", shareOn && !resultsUrl().empty());
	obs_data_array_t *browsers = obs_data_array_create();
	for (const BrowserCost &b : t.browsers) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "name", b.name.c_str());
		obs_data_set_string(item, "ids", b.uuids.c_str());
		obs_data_set_double(item, "cpu", b.cpu);
		obs_data_set_double(item, "mem", b.memory);
		obs_data_array_push_back(browsers, item);
		obs_data_release(item);
	}
	obs_data_set_array(run, "browsers", browsers);
	obs_data_array_release(browsers);
	if (snapshot)
		obs_data_set_obj(run, "snap", snapshot);

	obs_data_array_t *scenes = obs_data_array_create();
	for (const SceneResult &s : t.scenes) {
		obs_data_t *scene = obs_data_create();
		obs_data_set_string(scene, "name", s.name.c_str());
		obs_data_set_string(scene, "uuid", s.uuid.c_str());
		obs_data_set_double(scene, "ms", s.frameMs);
		obs_data_set_int(scene, "frames", s.frames);
		obs_data_set_int(scene, "missed", s.missed);
		obs_data_set_double(scene, "obsCpu", s.obsCpu);
		obs_data_set_double(scene, "pcCpu", s.pcCpu);
		obs_data_set_double(scene, "pcPeak", s.pcCpuPeak);
		obs_data_set_double(scene, "brCpu", s.browserCpu);
		obs_data_set_double(scene, "ram", s.ramUsed);
		obs_data_set_double(scene, "obsMem", s.obsMemory);
		obs_data_set_double(scene, "brMem", s.browserMemory);
		obs_data_set_double(scene, "fps", s.fps);
		obs_data_set_bool(scene, "haveGpu", s.haveGpu);
		if (s.haveGpu) {
			obs_data_set_double(scene, "gpu", s.gpu);
			obs_data_set_double(scene, "gpuPeak", s.gpuPeak);
			obs_data_set_double(scene, "gpuEnc", s.gpuEncode);
			obs_data_set_double(scene, "vram", s.vramUsed);
		}
		obs_data_set_bool(scene, "havePc", s.havePc);
		obs_data_set_bool(scene, "haveBr", s.haveBrowser);
		if (t.live) {
			obs_data_set_int(scene, "encFrames", s.encoderFrames);
			obs_data_set_int(scene, "skipped", s.skipped);
			obs_data_set_int(scene, "netFrames", s.streamFrames);
			obs_data_set_int(scene, "dropped", s.dropped);
			obs_data_set_double(scene, "mbps", s.mbps);
		}
		obs_data_array_t *costs = obs_data_array_create();
		for (const auto &entry : s.sources) {
			/* Too small to matter, and it keeps the file small. */
			if (entry.second.cpuMs + entry.second.gpuMs < 0.02)
				continue;
			obs_data_t *cost = obs_data_create();
			obs_data_set_string(cost, "id", entry.first.c_str());
			obs_data_set_string(cost, "name", entry.second.name.c_str());
			obs_data_set_string(cost, "type", entry.second.type.c_str());
			obs_data_set_double(cost, "cpu", entry.second.cpuMs);
			obs_data_set_double(cost, "gpu", entry.second.gpuMs);
			obs_data_array_push_back(costs, cost);
			obs_data_release(cost);
		}
		obs_data_set_array(scene, "src", costs);
		obs_data_array_release(costs);
		obs_data_array_push_back(scenes, scene);
		obs_data_release(scene);
	}
	obs_data_set_array(run, "scenes", scenes);
	obs_data_array_release(scenes);

	obs_data_array_push_back(savedRuns, run);
	obs_data_release(run);
	while (obs_data_array_count(savedRuns) > MAX_SAVED_RUNS)
		obs_data_array_erase(savedRuns, 0);
	saveRuns();
}

/* One page to load on its own in the one-at-a-time pass. Browser sources
 * that load the same page at the same size are measured once. */
struct BrowserJob {
	std::string name;
	std::string uuids;
	obs_data_t *settings = nullptr; /* holds a reference */
};

/* Seconds spent on each page: a baseline, time to load, then measuring. */
static const int BROWSER_BASE_SECONDS = 2;
static const int BROWSER_LOAD_SECONDS = 4;
static const int BROWSER_MEASURE_SECONDS = 4;
static const int BROWSER_JOB_SECONDS = BROWSER_BASE_SECONDS + BROWSER_LOAD_SECONDS + BROWSER_MEASURE_SECONDS;

#ifdef _WIN32
static const bool CAN_MEASURE_BROWSERS = true;
#else
static const bool CAN_MEASURE_BROWSERS = false;
#endif

static std::vector<BrowserJob> collectBrowserJobs(const ScanData &data)
{
	std::vector<BrowserJob> jobs;
	std::map<std::string, size_t> seen;
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (s.id != "browser_source" || s.uuid.empty() || isHidden(s))
			continue;
		obs_source_t *source = obs_get_source_by_uuid(s.uuid.c_str());
		if (!source)
			continue;
		obs_data_t *settings = obs_source_get_settings(source);
		obs_source_release(source);
		if (!settings)
			continue;
		const bool local = obs_data_get_bool(settings, "is_local_file");
		const std::string same = std::string(local ? "file|" : "url|") +
					 safe(obs_data_get_string(settings, local ? "local_file" : "url")) + "|" +
					 std::to_string(obs_data_get_int(settings, "width")) + "x" +
					 std::to_string(obs_data_get_int(settings, "height")) + "|" +
					 std::to_string(obs_data_get_int(settings, "fps")) + "|" +
					 safe(obs_data_get_string(settings, "css"));
		const auto hit = seen.find(same);
		if (hit != seen.end()) {
			jobs[hit->second].uuids += "," + s.uuid;
			obs_data_release(settings);
			continue;
		}
		seen[same] = jobs.size();
		BrowserJob job;
		job.name = s.name;
		job.uuids = s.uuid;
		job.settings = settings;
		jobs.push_back(job);
	}
	return jobs;
}

static void releaseBrowserJobs(std::vector<BrowserJob> &jobs)
{
	for (BrowserJob &job : jobs) {
		if (job.settings)
			obs_data_release(job.settings);
	}
	jobs.clear();
}

/* Everything report.js needs, as JSON. */
static std::string buildPageData(const ScanData &data)
{
	obs_data_t *page = obs_data_create();
	obs_data_set_string(page, "version", DISPLAY_VERSION);
	obs_data_set_bool(page, "streaming", obs_frontend_streaming_active());
	obs_data_set_bool(page, "recording", obs_frontend_recording_active());
	obs_data_set_int(page, "settle", SETTLE_SECONDS);
	obs_data_set_int(page, "testSeconds", testSeconds);
	obs_data_set_double(page, "speedDown", speedDown);
	obs_data_set_double(page, "speedUp", speedUp);

	/* Sharing results. Left out when this build has nowhere to send them. */
	const std::string url = resultsUrl();
	if (!url.empty()) {
		obs_data_t *share = obs_data_create();
		obs_data_set_string(share, "url", url.c_str());
		obs_data_set_bool(share, "asked", shareAsked);
		obs_data_set_bool(share, "on", shareOn);
		obs_data_set_string(share, "id", shareId.c_str());
		obs_data_set_string(share, "pic", readPicture().c_str());
		obs_data_set_obj(page, "share", share);
		obs_data_release(share);
	}

	/* The one-at-a-time pass only works where Tune-Up can read the
	 * browser helper programs. */
	std::vector<BrowserJob> jobs = collectBrowserJobs(data);
	obs_data_set_int(page, "browserJobs", CAN_MEASURE_BROWSERS ? (long long)jobs.size() : 0);
	releaseBrowserJobs(jobs);
	obs_data_set_int(page, "browserJobSeconds", BROWSER_JOB_SECONDS);

	const Hardware &pc = readHardware();
	obs_data_t *pcData = obs_data_create();
	obs_data_set_string(pcData, "cpu", pc.cpu.c_str());
	obs_data_set_int(pcData, "cores", pc.cores);
	obs_data_set_int(pcData, "threads", pc.threads);
	obs_data_set_double(pcData, "ram", pc.ramBytes);
	obs_data_set_string(pcData, "gpu", pc.gpu.c_str());
	obs_data_set_double(pcData, "vram", pc.vramBytes);
	obs_data_set_string(pcData, "encoder", streamEncoderName().c_str());
	obs_data_set_obj(page, "pc", pcData);
	obs_data_release(pcData);

	/* Kept as is: sources by name, cards by their title. */
	obs_data_array_t *keptList = obs_data_array_create();
	for (const std::string &uuid : keptUuids) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "id", uuid.c_str());
		std::string name = "A source that is no longer in OBS";
		for (obs_source_t *key : data.order) {
			if (data.sources.at(key).uuid == uuid) {
				name = data.sources.at(key).name;
				break;
			}
		}
		obs_data_set_string(item, "name", name.c_str());
		obs_data_array_push_back(keptList, item);
		obs_data_release(item);
	}
	for (const std::string &key : keptCards) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "key", key.c_str());
		std::string title = key;
		for (const GroupDef &def : GROUP_DEFS) {
			if (key == def.key) {
				title = def.one;
				break;
			}
		}
		const size_t mark = title.find("%zu ");
		if (mark != std::string::npos)
			title.erase(mark, 4);
		obs_data_set_string(item, "name", title.c_str());
		obs_data_array_push_back(keptList, item);
		obs_data_release(item);
	}
	obs_data_set_array(page, "kept", keptList);
	obs_data_array_release(keptList);

	long long testScenes = 0;
	long long emptyScenes = 0;
	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++) {
		if (sceneIsEmpty(scenes.sources.array[i]))
			emptyScenes++;
		else
			testScenes++;
	}
	obs_frontend_source_list_free(&scenes);
	obs_data_set_int(page, "testScenes", testScenes);
	obs_data_set_int(page, "emptyScenes", emptyScenes);

	obs_data_array_t *hiddenList = obs_data_array_create();
	for (const std::string &uuid : hiddenUuids) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "id", uuid.c_str());
		obs_data_array_push_back(hiddenList, item);
		obs_data_release(item);
	}
	obs_data_set_array(page, "hidden", hiddenList);
	obs_data_array_release(hiddenList);

	obs_data_array_t *sources = obs_data_array_create();
	for (obs_source_t *key : data.order) {
		const SourceInfo &s = data.sources.at(key);
		if (s.uuid.empty() || !s.hasVideo)
			continue;
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "id", s.uuid.c_str());
		obs_data_set_string(item, "name", s.name.c_str());
		obs_data_set_string(item, "type", s.typeLabel.c_str());
		obs_data_array_t *filters = obs_data_array_create();
		for (const FilterInfo &f : s.filters) {
			obs_data_t *filter = obs_data_create();
			obs_data_set_string(filter, "name", f.name.c_str());
			obs_data_set_string(filter, "kind", f.kind.c_str());
			obs_data_set_bool(filter, "on", f.enabled);
			obs_data_array_push_back(filters, filter);
			obs_data_release(filter);
		}
		obs_data_set_array(item, "filters", filters);
		obs_data_array_release(filters);
		obs_data_array_push_back(sources, item);
		obs_data_release(item);
	}
	obs_data_set_array(page, "sources", sources);
	obs_data_array_release(sources);

	if (savedRuns)
		obs_data_set_array(page, "runs", savedRuns);

	const char *json = obs_data_get_json(page);
	std::string out = json ? json : "{}";
	obs_data_release(page);

	/* The JSON sits inside a script tag, so nothing in it may close one. */
	size_t at = 0;
	while ((at = out.find("</", at)) != std::string::npos) {
		out.replace(at, 2, "<\\/");
		at += 3;
	}
	return out;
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

/* ------------------------------------------------------------------ */
/* Offline test                                                        */

/* Reads what OBS itself can't report: how busy the whole PC is, and what
 * the browser helper programs (browser sources and docks) are using. */
struct PcSampler {
	bool haveCpu = false;
	bool haveBrowser = false;
	bool haveGpu = false;
	double cpu = 0.0;
	double browserCpu = 0.0;
	double browserMemory = 0.0;
	double gpu = 0.0;       /* busiest 3D engine of the graphics card, percent */
	double gpuEncode = 0.0; /* its video encoder, percent */
	double gpuMemory = 0.0; /* graphics memory in use, bytes */

#ifdef _WIN32
	uint64_t lastIdle = 0;
	uint64_t lastTotal = 0;
	bool primed = false;
	uint64_t lastWall = 0;
	std::map<unsigned long, uint64_t> lastTimes;
	PDH_HQUERY gpuQuery = nullptr;
	PDH_HCOUNTER gpuCounter = nullptr;
	PDH_HCOUNTER gpuMemoryCounter = nullptr;

	/* Windows reports graphics card use through its performance counters,
	 * the same numbers Task Manager shows. */
	void openGpu()
	{
		if (gpuQuery)
			return;
		if (PdhOpenQueryW(nullptr, 0, &gpuQuery) != ERROR_SUCCESS) {
			gpuQuery = nullptr;
			return;
		}
		if (PdhAddEnglishCounterW(gpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &gpuCounter) !=
		    ERROR_SUCCESS)
			gpuCounter = nullptr;
		if (PdhAddEnglishCounterW(gpuQuery, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0,
					  &gpuMemoryCounter) != ERROR_SUCCESS)
			gpuMemoryCounter = nullptr;
		PdhCollectQueryData(gpuQuery);
	}

	void closeGpu()
	{
		if (gpuQuery)
			PdhCloseQuery(gpuQuery);
		gpuQuery = nullptr;
		gpuCounter = nullptr;
		gpuMemoryCounter = nullptr;
	}

	/* Reads every instance of one counter into name and value pairs. */
	static bool readCounter(PDH_HCOUNTER counter, std::vector<std::pair<std::wstring, double>> &out)
	{
		if (!counter)
			return false;
		DWORD size = 0;
		DWORD count = 0;
		if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr) !=
		    (PDH_STATUS)PDH_MORE_DATA)
			return false;
		std::vector<unsigned char> buffer(size);
		auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buffer.data());
		if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS)
			return false;
		for (DWORD i = 0; i < count; i++) {
			if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
			    items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
				continue;
			out.push_back({items[i].szName ? items[i].szName : L"", items[i].FmtValue.doubleValue});
		}
		return true;
	}

	void sampleGpu()
	{
		haveGpu = false;
		if (!gpuQuery || !gpuCounter || PdhCollectQueryData(gpuQuery) != ERROR_SUCCESS)
			return;

		/* One line per program per engine. Add the programs together,
		 * then take the busiest engine, as Task Manager does. */
		std::vector<std::pair<std::wstring, double>> values;
		if (!readCounter(gpuCounter, values))
			return;
		std::map<std::wstring, double> engines;
		for (const auto &value : values) {
			const size_t at = value.first.find(L"_luid_");
			engines[at == std::wstring::npos ? value.first : value.first.substr(at)] += value.second;
		}
		double render = 0.0;
		double encode = 0.0;
		for (const auto &engine : engines) {
			if (engine.first.find(L"engtype_VideoEncode") != std::wstring::npos)
				encode = std::max(encode, engine.second);
			else if (engine.first.find(L"engtype_3D") != std::wstring::npos)
				render = std::max(render, engine.second);
		}
		gpu = std::min(100.0, render);
		gpuEncode = std::min(100.0, encode);

		values.clear();
		gpuMemory = 0.0;
		if (readCounter(gpuMemoryCounter, values)) {
			for (const auto &value : values)
				gpuMemory = std::max(gpuMemory, value.second);
		}
		haveGpu = true;
	}

	static uint64_t ticks(const FILETIME &t)
	{
		return ((uint64_t)t.dwHighDateTime << 32) | (uint64_t)t.dwLowDateTime;
	}

	void sample()
	{
		haveCpu = false;
		haveBrowser = false;

		FILETIME idleTime, kernelTime, userTime;
		if (GetSystemTimes(&idleTime, &kernelTime, &userTime)) {
			const uint64_t idle = ticks(idleTime);
			const uint64_t total = ticks(kernelTime) + ticks(userTime);
			if (primed && total > lastTotal) {
				const double span = (double)(total - lastTotal);
				cpu = 100.0 * (1.0 - (double)(idle - lastIdle) / span);
				cpu = std::max(0.0, std::min(100.0, cpu));
				haveCpu = true;
			}
			lastIdle = idle;
			lastTotal = total;
		}

		const uint64_t wall = os_gettime_ns();
		std::map<unsigned long, uint64_t> times;
		double memory = 0.0;
		const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snapshot != INVALID_HANDLE_VALUE) {
			const DWORD self = GetCurrentProcessId();
			PROCESSENTRY32W entry = {};
			entry.dwSize = sizeof(entry);
			if (Process32FirstW(snapshot, &entry)) {
				do {
					if (entry.th32ParentProcessID != self ||
					    _wcsicmp(entry.szExeFile, L"obs-browser-page.exe") != 0)
						continue;
					const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
									   entry.th32ProcessID);
					if (!process)
						continue;
					FILETIME created, exited, kernel, user;
					if (GetProcessTimes(process, &created, &exited, &kernel, &user))
						times[(unsigned long)entry.th32ProcessID] = ticks(kernel) + ticks(user);
					PROCESS_MEMORY_COUNTERS counters = {};
					counters.cb = sizeof(counters);
					if (GetProcessMemoryInfo(process, &counters, sizeof(counters)))
						memory += (double)counters.WorkingSetSize;
					CloseHandle(process);
				} while (Process32NextW(snapshot, &entry));
			}
			CloseHandle(snapshot);

			if (primed && wall > lastWall) {
				uint64_t used = 0;
				for (const auto &now : times) {
					const auto before = lastTimes.find(now.first);
					if (before != lastTimes.end() && now.second >= before->second)
						used += now.second - before->second;
				}
				/* Process times are in 100 ns steps. */
				const double span = (double)(wall - lastWall) / 100.0;
				const int cores = std::max(1, os_get_logical_cores());
				browserCpu = 100.0 * (double)used / (span * (double)cores);
				browserMemory = memory;
				haveBrowser = true;
			}
			lastTimes = times;
		}
		lastWall = wall;
		primed = true;
		sampleGpu();
	}
#else
	void sample() {}
	void openGpu() {}
	void closeGpu() {}
#endif
};

struct TestState {
	bool running = false;
	bool live = false;        /* a live test: the stream is measured too */
	bool endStream = false;   /* end the stream when the test is done */
	bool waiting = false;     /* waiting for the stream to start */
	bool streamEnded = false; /* the stream stopped on its own */
	int waited = 0;
	std::vector<obs_source_t *> scenes; /* each one holds a reference */
	obs_source_t *original = nullptr;
	obs_data_t *snapshot = nullptr;
	size_t index = 0;
	int elapsed = 0;      /* seconds in the current scene */
	int totalElapsed = 0; /* seconds since measuring started */
	os_cpu_usage_info_t *cpu = nullptr;
	PcSampler pc;
	uint32_t startFrames = 0;
	uint32_t startMissed = 0;
	uint32_t startEncoderFrames = 0;
	uint32_t startSkipped = 0;
	int startStreamFrames = 0;
	int startDropped = 0;
	uint64_t startBytes = 0;
	uint64_t startTime = 0;
	SceneResult current;
	TestResult result;

	/* The one-at-a-time pass over the browser sources, after the scenes. */
	bool browserPhase = false;
	std::vector<BrowserJob> jobs;
	size_t job = 0;
	int jobTick = 0;
	obs_source_t *probe = nullptr; /* the page being measured */
	double baseCpu = 0.0;
	double baseMemory = 0.0;
	double probeCpu = 0.0;
	double probeMemory = 0.0;
	QPointer<QLabel> browserStatus;

	QPointer<QDialog> dialog;
	QPointer<QProgressBar> bar;
	QPointer<QLabel> timeLeft;
	QPointer<QLabel> sceneStatus;
	QPointer<QTimer> timer;
};

static TestState test;

/* How long to wait for the stream to start before giving up. */
static const int STREAM_START_SECONDS = 45;

#ifdef TUNEUP_SOURCE_PROFILER
static void activeSourceEnum(obs_source_t *, obs_source_t *child, void *param)
{
	auto *list = static_cast<std::vector<obs_source_t *> *>(param);
	if (child && obs_source_get_type(child) == OBS_SOURCE_TYPE_INPUT &&
	    std::find(list->begin(), list->end(), child) == list->end())
		list->push_back(child);
}
#endif

/* Where the frame and stream counters stand, read when a scene has settled
 * and again when it is done. */
static void readCounters(uint32_t &frames, uint32_t &missed, uint32_t &encoderFrames, uint32_t &skipped,
			 int &streamFrames, int &dropped, uint64_t &bytes)
{
	frames = obs_get_total_frames();
	missed = obs_get_lagged_frames();
	encoderFrames = 0;
	skipped = 0;
	streamFrames = 0;
	dropped = 0;
	bytes = 0;
	if (!test.live)
		return;
	video_t *video = obs_get_video();
	if (video) {
		encoderFrames = video_output_get_total_frames(video);
		skipped = video_output_get_skipped_frames(video);
	}
	obs_output_t *output = obs_frontend_get_streaming_output();
	if (output) {
		streamFrames = obs_output_get_total_frames(output);
		dropped = obs_output_get_frames_dropped(output);
		bytes = obs_output_get_total_bytes(output);
		obs_output_release(output);
	}
}

/* One second's worth of numbers for the scene being measured. */
static void takeSample(double obsCpu)
{
	SceneResult &r = test.current;
	r.samples++;
	r.obsCpu += obsCpu;
	if (test.pc.haveCpu) {
		r.havePc = true;
		r.pcCpu += test.pc.cpu;
		r.pcCpuPeak = std::max(r.pcCpuPeak, test.pc.cpu);
	}
	if (test.pc.haveBrowser) {
		r.haveBrowser = true;
		r.browserCpu += test.pc.browserCpu;
		r.browserMemory += test.pc.browserMemory;
	}
	if (test.pc.haveGpu) {
		r.haveGpu = true;
		r.gpu += test.pc.gpu;
		r.gpuPeak = std::max(r.gpuPeak, test.pc.gpu);
		r.gpuEncode += test.pc.gpuEncode;
		r.vramUsed += test.pc.gpuMemory;
	}
	const double totalMemory = (double)os_get_sys_total_size();
	if (totalMemory > 0.0)
		r.ramUsed += 100.0 * (1.0 - (double)os_get_sys_free_size() / totalMemory);
	r.obsMemory += (double)os_get_proc_resident_size();
	r.fps += obs_get_active_fps();
	r.frameMs += (double)obs_get_average_frame_time_ns() / 1000000.0;

#ifdef TUNEUP_SOURCE_PROFILER
	std::vector<obs_source_t *> active;
	obs_source_enum_active_tree(test.scenes[test.index], activeSourceEnum, &active);
	for (obs_source_t *source : active) {
		profiler_result_t cost;
		if (!source_profiler_fill_result(source, &cost))
			continue;
		const std::string uuid = safe(obs_source_get_uuid(source));
		if (uuid.empty())
			continue;
		SourceCost &c = r.sources[uuid];
		if (c.samples == 0) {
			c.name = safe(obs_source_get_name(source));
			c.type = typeLabelFor(safe(obs_source_get_unversioned_id(source)), source);
		}
		c.samples++;
		c.cpuMs += (double)(cost.tick_avg + cost.render_sum) / 1000000.0;
		c.gpuMs += (double)cost.render_gpu_sum / 1000000.0;
	}
#endif
}

/* Turns the running totals into averages and stores the scene. */
static void finishScene()
{
	SceneResult &r = test.current;
	if (r.samples > 0) {
		const double n = (double)r.samples;
		r.obsCpu /= n;
		r.pcCpu /= n;
		r.browserCpu /= n;
		r.browserMemory /= n;
		r.gpu /= n;
		r.gpuEncode /= n;
		r.vramUsed /= n;
		r.ramUsed /= n;
		r.obsMemory /= n;
		r.fps /= n;
		r.frameMs /= n;
		for (auto &entry : r.sources) {
			/* Averaged over the whole scene, so a source that was only
			 * on screen for part of it counts for that part. */
			entry.second.cpuMs /= n;
			entry.second.gpuMs /= n;
		}

		uint32_t frames, missed, encoderFrames, skipped;
		int streamFrames, dropped;
		uint64_t bytes;
		readCounters(frames, missed, encoderFrames, skipped, streamFrames, dropped, bytes);
		r.frames = frames - test.startFrames;
		r.missed = missed - test.startMissed;
		if (test.live) {
			r.encoderFrames = encoderFrames - test.startEncoderFrames;
			r.skipped = skipped - test.startSkipped;
			r.streamFrames = std::max(0, streamFrames - test.startStreamFrames);
			r.dropped = std::max(0, dropped - test.startDropped);
			const double seconds = (double)(os_gettime_ns() - test.startTime) / 1000000000.0;
			if (seconds > 0.0 && bytes >= test.startBytes)
				r.mbps = (double)(bytes - test.startBytes) * 8.0 / seconds / 1000000.0;
		}
		test.result.scenes.push_back(r);
	}
	test.current = SceneResult();
}

static void beginScene()
{
	obs_source_t *scene = test.scenes[test.index];
	test.current = SceneResult();
	test.current.name = safe(obs_source_get_name(scene));
	test.current.uuid = safe(obs_source_get_uuid(scene));
	test.elapsed = 0;
	obs_frontend_set_current_scene(scene);
}

static void removeProbe()
{
	if (!test.probe)
		return;
	obs_source_dec_showing(test.probe);
	obs_source_release(test.probe);
	test.probe = nullptr;
}

/* Loads one page on its own, out of sight and silent, so the extra CPU and
 * memory it needs can be measured. The streamer's own source isn't touched. */
static void addProbe(const BrowserJob &job)
{
	obs_data_t *settings = obs_data_create();
	obs_data_apply(settings, job.settings);
	obs_data_set_bool(settings, "shutdown", false);
	obs_data_set_bool(settings, "restart_when_active", false);
	obs_data_set_bool(settings, "reroute_audio", true);
	test.probe = obs_source_create_private("browser_source", "Tune-Up test", settings);
	obs_data_release(settings);
	if (test.probe) {
		obs_source_set_muted(test.probe, true);
		obs_source_inc_showing(test.probe);
	}
}

/* One second of the one-at-a-time pass. Returns false when it is done. */
static bool browserTick()
{
	if (test.job >= test.jobs.size())
		return false;
	test.jobTick++;
	const double cpu = test.pc.haveBrowser ? test.pc.browserCpu : 0.0;
	const double memory = test.pc.haveBrowser ? test.pc.browserMemory : 0.0;

	if (test.jobTick <= BROWSER_BASE_SECONDS) {
		if (test.jobTick == 1) {
			test.baseCpu = 0.0;
			test.baseMemory = 0.0;
			test.probeCpu = 0.0;
			test.probeMemory = 0.0;
		}
		test.baseCpu += cpu / (double)BROWSER_BASE_SECONDS;
		test.baseMemory += memory / (double)BROWSER_BASE_SECONDS;
		if (test.jobTick == BROWSER_BASE_SECONDS)
			addProbe(test.jobs[test.job]);
	} else if (test.jobTick > BROWSER_BASE_SECONDS + BROWSER_LOAD_SECONDS) {
		test.probeCpu += cpu / (double)BROWSER_MEASURE_SECONDS;
		test.probeMemory += memory / (double)BROWSER_MEASURE_SECONDS;
	}

	if (test.jobTick >= BROWSER_JOB_SECONDS) {
		BrowserCost cost;
		cost.name = test.jobs[test.job].name;
		cost.uuids = test.jobs[test.job].uuids;
		cost.cpu = std::max(0.0, test.probeCpu - test.baseCpu);
		cost.memory = std::max(0.0, test.probeMemory - test.baseMemory);
		if (test.probe)
			test.result.browsers.push_back(cost);
		removeProbe();
		test.job++;
		test.jobTick = 0;
		if (test.job >= test.jobs.size()) {
			test.result.browsersMeasured = true;
			return false;
		}
	}
	return true;
}

static void updateProgress()
{
	const int perScene = SETTLE_SECONDS + test.result.secondsPerScene;
	const int total = perScene * (int)test.scenes.size() + BROWSER_JOB_SECONDS * (int)test.jobs.size();
	const int left = std::max(0, total - test.totalElapsed);
	if (test.bar) {
		test.bar->setRange(0, total);
		test.bar->setValue(std::min(total, test.totalElapsed));
	}
	if (test.timeLeft)
		test.timeLeft->setText(QString("%1:%2 left").arg(left / 60).arg(left % 60, 2, 10, QChar('0')));
	if (test.browserStatus) {
		if (test.jobs.empty()) {
			test.browserStatus->setText("None to measure");
		} else if (!test.browserPhase) {
			test.browserStatus->setText("Waiting");
		} else if (test.job < test.jobs.size()) {
			QString name = QString::fromUtf8(test.jobs[test.job].name.c_str());
			if (name.size() > 28)
				name = name.left(27) + QString::fromUtf8("\xE2\x80\xA6");
			test.browserStatus->setText(
				QString("%1 of %2: %3").arg(test.job + 1).arg(test.jobs.size()).arg(name));
		}
	}
	if (!test.sceneStatus)
		return;
	if (test.waiting) {
		test.sceneStatus->setText("Starting your stream");
	} else if (test.browserPhase) {
		test.sceneStatus->setText("Done");
	} else if (test.index < test.scenes.size()) {
		QString name = QString::fromUtf8(obs_source_get_name(test.scenes[test.index]));
		if (name.size() > 34)
			name = name.left(33) + QString::fromUtf8("\xE2\x80\xA6");
		test.sceneStatus->setText(
			QString("Scene %1 of %2: %3").arg(test.index + 1).arg(test.scenes.size()).arg(name));
	}
}

/* Ends the test, puts OBS back on the scene it started on and shows the
 * report. Anything measured so far is kept. */
static void finishTest(bool stopped, bool showResults)
{
	if (!test.running)
		return;
	test.running = false;

	if (test.timer)
		test.timer->stop();

#ifdef TUNEUP_SOURCE_PROFILER
	source_profiler_gpu_enable(false);
	source_profiler_enable(false);
#endif
	if (test.cpu) {
		os_cpu_usage_info_destroy(test.cpu);
		test.cpu = nullptr;
	}
	test.pc.closeGpu();
	removeProbe();
	releaseBrowserJobs(test.jobs);

	if (test.original) {
		if (showResults)
			obs_frontend_set_current_scene(test.original);
		obs_source_release(test.original);
		test.original = nullptr;
	}
	for (obs_source_t *scene : test.scenes)
		obs_source_release(scene);
	test.scenes.clear();

	/* End the stream when the streamer asked for that, or when Tune-Up
	 * started it and the test was stopped before it was up. */
	if (test.live && showResults && !test.streamEnded &&
	    (test.waiting || (test.endStream && obs_frontend_streaming_active())))
		obs_frontend_streaming_stop();

	test.result.stopped = stopped;
	test.result.valid = !test.result.scenes.empty();
	if (test.result.valid)
		saveRun(test.result, test.snapshot);
	if (test.snapshot) {
		obs_data_release(test.snapshot);
		test.snapshot = nullptr;
	}
	obs_log(LOG_INFO, "%s test %s: %zu of %zu scenes measured", test.live ? "live" : "offline",
		stopped ? "stopped" : "finished", test.result.scenes.size(), test.result.scenesPlanned);
	test.result = TestResult();
	test.current = SceneResult();

	if (test.dialog) {
		test.dialog->hide();
		test.dialog->deleteLater();
	}

	if (showResults) {
		if (tuneUpWindow)
			QTimer::singleShot(0, tuneUpWindow, []() { runSettingsScan(nullptr); });
		else
			runSettingsScan(nullptr);
	}
}

static void onTestTick()
{
	if (!test.running)
		return;

	/* A live test doesn't start measuring until the stream is up. */
	if (test.waiting) {
		test.waited++;
		if (obs_frontend_streaming_active()) {
			test.waiting = false;
			beginScene();
		} else if (test.waited >= STREAM_START_SECONDS) {
			obs_log(LOG_WARNING, "live test: the stream did not start, so the test was stopped");
			finishTest(true, true);
			return;
		}
		updateProgress();
		return;
	}

	test.elapsed++;
	test.totalElapsed++;

	/* Read every second, including while a scene settles, so each reading
	 * covers one second. */
	const double obsCpu = test.cpu ? os_cpu_usage_info_query(test.cpu) : 0.0;
	test.pc.sample();

	if (test.browserPhase) {
		if (!browserTick()) {
			finishTest(false, true);
			return;
		}
		updateProgress();
		return;
	}

	if (test.elapsed == SETTLE_SECONDS) {
		readCounters(test.startFrames, test.startMissed, test.startEncoderFrames, test.startSkipped,
			     test.startStreamFrames, test.startDropped, test.startBytes);
		test.startTime = os_gettime_ns();
	} else if (test.elapsed > SETTLE_SECONDS) {
		takeSample(obsCpu);
	}

	if (test.elapsed >= SETTLE_SECONDS + test.result.secondsPerScene) {
		finishScene();
		test.index++;
		if (test.index >= test.scenes.size()) {
			/* Scenes are done. Go back to the starting scene and measure
			 * the browser sources one at a time, where that can be read. */
			if (test.jobs.empty() || !test.pc.haveBrowser) {
				finishTest(false, true);
				return;
			}
			if (test.original)
				obs_frontend_set_current_scene(test.original);
			test.browserPhase = true;
			test.job = 0;
			test.jobTick = 0;
			updateProgress();
			return;
		}
		beginScene();
	}
	updateProgress();
}

static QWidget *stageRow(QWidget *parent, const char *dotColor, const char *name, QLabel *status)
{
	QWidget *row = new QWidget(parent);
	QHBoxLayout *layout = new QHBoxLayout(row);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(10);
	QLabel *dot = new QLabel(QString::fromUtf8("\xE2\x97\x8F"), row);
	dot->setStyleSheet(QString("color:%1;font-size:13px;").arg(dotColor));
	QLabel *label = new QLabel(name, row);
	status->setParent(row);
	status->setStyleSheet("color:#8c95a3;");
	layout->addWidget(dot);
	layout->addWidget(label);
	layout->addStretch(1);
	layout->addWidget(status);
	return row;
}

static void showProgressWindow()
{
	QWidget *parent = tuneUpWindow ? static_cast<QWidget *>(tuneUpWindow.data())
				       : static_cast<QWidget *>(obs_frontend_get_main_window());
	QDialog *dialog = new QDialog(parent);
	dialog->setWindowTitle("Tune-Up");
	dialog->setModal(true);
	dialog->setFixedWidth(480);
	dialog->setStyleSheet("QDialog{background:#181c23;}"
			      "QLabel{color:#e9edf2;font-size:14px;}"
			      "QProgressBar{background:#232831;border:none;border-radius:5px;max-height:10px;"
			      "min-height:10px;}"
			      "QProgressBar::chunk{background:#14D9C4;border-radius:5px;}"
			      "QPushButton{background:transparent;color:#e9edf2;border:1px solid #2a303a;"
			      "border-radius:8px;padding:7px 18px;font-size:14px;font-weight:600;}"
			      "QPushButton:hover{border-color:#14D9C4;color:#14D9C4;}");

	QVBoxLayout *layout = new QVBoxLayout(dialog);
	layout->setContentsMargins(22, 20, 22, 20);
	layout->setSpacing(12);

	QHBoxLayout *top = new QHBoxLayout();
	QLabel *title = new QLabel(test.live ? "Live test running" : "Offline test running", dialog);
	title->setStyleSheet("font-size:18px;font-weight:700;");
	QLabel *timeLeft = new QLabel(dialog);
	timeLeft->setStyleSheet("color:#8c95a3;");
	top->addWidget(title);
	top->addStretch(1);
	top->addWidget(timeLeft);
	layout->addLayout(top);

	QProgressBar *bar = new QProgressBar(dialog);
	bar->setTextVisible(false);
	layout->addWidget(bar);

	QLabel *sceneStatus = new QLabel(dialog);
	layout->addWidget(stageRow(dialog, "#3DFF7A", "Settings scan", new QLabel("Done")));
	layout->addWidget(stageRow(dialog, "#14D9C4", "Measuring scenes", sceneStatus));
	QLabel *browserStatus = new QLabel(dialog);
	layout->addWidget(stageRow(dialog, "#2E9BFF", "Browser sources, one at a time", browserStatus));
	layout->addWidget(stageRow(dialog, "#4a505c", "Building report", new QLabel("Waiting")));

	QLabel *note = new QLabel("Leave the PC alone until this finishes. Anything else you do on it is counted "
				  "in the CPU numbers.",
				  dialog);
	note->setWordWrap(true);
	note->setStyleSheet("color:#8c95a3;font-size:13px;");
	layout->addWidget(note);

	QHBoxLayout *bottom = new QHBoxLayout();
	QPushButton *stop = new QPushButton("Stop test", dialog);
	stop->setAutoDefault(false);
	bottom->addStretch(1);
	bottom->addWidget(stop);
	layout->addLayout(bottom);

	QTimer *timer = new QTimer(dialog);
	timer->setInterval(1000);
	QObject::connect(timer, &QTimer::timeout, dialog, []() { onTestTick(); });
	QObject::connect(stop, &QPushButton::clicked, dialog, []() { finishTest(true, true); });
	/* Closing the window stops the test too. */
	QObject::connect(dialog, &QDialog::finished, dialog, [](int) { finishTest(true, true); });

	test.dialog = dialog;
	test.bar = bar;
	test.timeLeft = timeLeft;
	test.sceneStatus = sceneStatus;
	test.browserStatus = browserStatus;
	test.timer = timer;

	updateProgress();
	dialog->show();
	timer->start();
}

/* Switches through every scene that has something in it, in the order of
 * the Scenes list, and measures each one. An offline test streams and
 * records nothing. A live test measures the stream as well, and starts it
 * first if the streamer isn't live yet. */
static void startTest(bool live, int seconds, bool endStream)
{
	if (test.running)
		return;
	if (seconds != 15 && seconds != 30 && seconds != 60 && seconds != 120)
		seconds = 30;
	if (seconds != testSeconds) {
		testSeconds = seconds;
		saveSettings();
	}

	/* An offline test switches scenes, which would change a running
	 * stream or recording. */
	if (!live && (obs_frontend_streaming_active() || obs_frontend_recording_active())) {
		runSettingsScan(nullptr);
		return;
	}

	test = TestState();
	test.live = live;
	test.endStream = live && endStream;

	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++) {
		/* Empty scenes are skipped: there is nothing in them to measure. */
		if (sceneIsEmpty(scenes.sources.array[i])) {
			test.result.skippedEmpty++;
			continue;
		}
		obs_source_t *scene = obs_source_get_ref(scenes.sources.array[i]);
		if (scene)
			test.scenes.push_back(scene);
	}
	obs_frontend_source_list_free(&scenes);
	if (test.scenes.empty()) {
		test = TestState();
		return;
	}

	ScanData scan;
	obs_enum_scenes(sceneEnum, &scan);
	obs_enum_sources(inputEnum, &scan);
	test.snapshot = buildSnapshot(scan);
	if (CAN_MEASURE_BROWSERS)
		test.jobs = collectBrowserJobs(scan);
	test.pc.openGpu();

	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi) && ovi.fps_den)
		test.result.targetFps = (double)ovi.fps_num / (double)ovi.fps_den;
	test.result.when = stampText();
	test.result.live = live;
	test.result.secondsPerScene = seconds;
	test.result.scenesPlanned = test.scenes.size();

	test.original = obs_frontend_get_current_scene();
	test.cpu = os_cpu_usage_info_start();
#ifdef TUNEUP_SOURCE_PROFILER
	source_profiler_enable(true);
	source_profiler_gpu_enable(true);
#endif
	test.running = true;

	obs_log(LOG_INFO, "%s test started: %zu scenes, %d seconds each, %zu empty scenes skipped",
		live ? "live" : "offline", test.scenes.size(), seconds, test.result.skippedEmpty);

	if (live && !obs_frontend_streaming_active()) {
		/* OBS may ask its own questions here before it goes live. */
		test.waiting = true;
		obs_frontend_streaming_start();
	} else {
		beginScene();
	}
	showProgressWindow();
}

/* Switches OBS to a scene picked in the report. */
static void goToScene(const std::string &uuid)
{
	if (uuid.empty() || blocksSceneSwitch())
		return;
	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++) {
		obs_source_t *scene = scenes.sources.array[i];
		if (uuid != safe(obs_source_get_uuid(scene)))
			continue;
		if (obs_frontend_preview_program_mode_active())
			obs_frontend_set_current_preview_scene(scene);
		else
			obs_frontend_set_current_scene(scene);
		break;
	}
	obs_frontend_source_list_free(&scenes);
}

static void openWebAddress(const char *address)
{
#ifdef _WIN32
	wchar_t *wide = nullptr;
	os_utf8_to_wcs_ptr(address, 0, &wide);
	if (wide) {
		ShellExecuteW(nullptr, L"open", wide, nullptr, nullptr, SW_SHOWNORMAL);
		bfree(wide);
	}
#else
	UNUSED_PARAMETER(address);
#endif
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

	if (command == "offline" || command == "live") {
		const bool live = command == "live";
		const int seconds = ids[0].toInt();
		const bool endStream = ids.size() > 1 && ids[1] == "1";
		/* Started after this message has finished being handled. */
		QTimer::singleShot(0, qApp, [live, seconds, endStream]() { startTest(live, seconds, endStream); });
		return;
	}
	if (command == "seconds") {
		const int seconds = ids[0].toInt();
		if (seconds == 15 || seconds == 30 || seconds == 60 || seconds == 120) {
			testSeconds = seconds;
			saveSettings();
		}
		return;
	}
	if (command == "speed") {
		if (ids.size() > 1) {
			const double down = ids[0].toDouble();
			const double up = ids[1].toDouble();
			if (down > 0.0 && up > 0.0) {
				speedDown = down;
				speedUp = up;
				saveSettings();
			}
		}
		return;
	}
	if (command == "share") {
		/* The streamer's answer in the sharing window, or the switch in
		 * Settings. The page has already updated itself. */
		shareAsked = true;
		shareOn = ids[0] == "1" && !resultsUrl().empty();
		if (shareOn && shareId.empty()) {
			char *id = os_generate_uuid();
			if (id) {
				shareId = id;
				bfree(id);
			}
		}
		saveSettings();
		return;
	}
	if (command == "sent") {
		/* The page sent a run, so it isn't sent again. */
		const long long number = ids[0].toLongLong();
		const size_t count = savedRuns ? obs_data_array_count(savedRuns) : 0;
		for (size_t i = 0; i < count; i++) {
			obs_data_t *run = obs_data_array_item(savedRuns, i);
			if (obs_data_get_int(run, "n") == number)
				obs_data_set_bool(run, "sent", true);
			obs_data_release(run);
		}
		saveRuns();
		return;
	}
	if (command == "openspeed") {
		openWebAddress("https://www.speedtest.net/");
		return;
	}
	if (command == "scene") {
		goToScene(ids[0].toStdString());
		return;
	}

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

	if (command == "keep" || command == "unkeep" || command == "keepcard" || command == "unkeepcard") {
		for (const QString &id : ids) {
			const std::string value = id.toStdString();
			if (command == "keep")
				keptUuids.insert(value);
			else if (command == "unkeep")
				keptUuids.erase(value);
			else if (command == "keepcard")
				keptCards.insert(value);
			else
				keptCards.erase(value);
		}
		saveHidden();
		/* Scan again so the suggestions follow the change. */
		if (tuneUpWindow)
			QTimer::singleShot(0, tuneUpWindow, []() { runSettingsScan(nullptr); });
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
	const std::string report = buildReport(data, groups, ovi, haveVideo, buildPageData(data));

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
	/* A test holds on to the scenes, so it has to let go before OBS
	 * closes or loads another scene collection. */
	if (event == OBS_FRONTEND_EVENT_EXIT || event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP)
		finishTest(true, false);
	/* The stream ended during a live test, so there is nothing left to
	 * measure. What was measured is kept. */
	if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPED && test.running && test.live) {
		test.streamEnded = true;
		finishTest(true, true);
	}
	if (event == OBS_FRONTEND_EVENT_EXIT && tuneUpWindow)
		tuneUpWindow->close();
}

bool obs_module_load(void)
{
	loadHidden();
	loadState();
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	obs_frontend_add_tools_menu_item("Tune-Up", runSettingsScan, nullptr);
	obs_log(LOG_INFO, "plugin loaded successfully (version %s, %s)", PLUGIN_VERSION, DISPLAY_VERSION);
	return true;
}

void obs_module_unload(void)
{
	if (savedRuns) {
		obs_data_array_release(savedRuns);
		savedRuns = nullptr;
	}
	obs_log(LOG_INFO, "plugin unloaded");
}
