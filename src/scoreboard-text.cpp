// Scoreboard / StatCrew Text Source for OBS Studio
//
// A text source whose content is pulled live from a data file in a folder:
//   scoreboard.json  (Scoreboard Data)
//   bbgame.xml       (StatCrew Basketball)
//   sogame.xml       (StatCrew Soccer)
//   vbgame.xml       (StatCrew Volleyball)
//   fbgame.xml       (StatCrew Football)
//   hkgame.xml       (StatCrew Hockey)
//
// The "Element" dropdown is built by reading the actual file, so every field
// that exists in your data (JSON keys, XML attributes) is selectable.
// All normal text options (font, color, outline, gradient...) come from the
// built-in OBS text source, which this plugin wraps.

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>
#include <util/bmem.h>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QObject>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

OBS_DECLARE_MODULE()

namespace fs = std::filesystem;

/* ------------------------------------------------------------------ */
/* Data model                                                          */
/* ------------------------------------------------------------------ */

struct Entry {
	std::string key;   // stable path used to look the value up
	std::string label; // human readable name shown in the dropdown
	std::string value; // current value
};

struct SrcDef {
	const char *id;
	const char *label;
	const char *file;
};

static const SrcDef kSources[] = {
	{"scoreboard", "Scoreboard Data", "scoreboard.json"},
	{"bb", "StatCrew Basketball", "bbgame.xml"},
	{"so", "StatCrew Soccer", "sogame.xml"},
	{"vb", "StatCrew Volleyball", "vbgame.xml"},
	{"fb", "StatCrew Football", "fbgame.xml"},
	{"hk", "StatCrew Hockey", "hkgame.xml"},
	{"fl", "FinishLynx", "results.json"},
	{"fbstats", "Atha-Group Football Stats", "stats.json"},
	{"hytek", "HyTek Meet Manager TF", "hytek.json"},
};

static const SrcDef *find_src(const std::string &id)
{
	for (const auto &s : kSources)
		if (id == s.id)
			return &s;
	return nullptr;
}

static const size_t kMaxEntries = 8000;

static std::string join(const std::string &a, const std::string &b, const char *sep)
{
	if (b.empty())
		return a;
	return a.empty() ? b : a + sep + b;
}

static std::string lower(std::string s)
{
	for (auto &c : s)
		c = (char)std::tolower((unsigned char)c);
	return s;
}

static std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && std::isspace((unsigned char)s[a]))
		a++;
	while (b > a && std::isspace((unsigned char)s[b - 1]))
		b--;
	return s.substr(a, b - a);
}

static std::string capitalize(std::string s)
{
	if (!s.empty())
		s[0] = (char)std::toupper((unsigned char)s[0]);
	return s;
}

static bool read_file(const fs::path &p, std::string &out)
{
	std::ifstream f(p, std::ios::binary);
	if (!f)
		return false;
	std::stringstream ss;
	ss << f.rdbuf();
	out = ss.str();
	// strip UTF-8 BOM
	if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB &&
	    (unsigned char)out[2] == 0xBF)
		out.erase(0, 3);
	return true;
}

/* ------------------------------------------------------------------ */
/* JSON (scoreboard.json) via libobs' obs_data                         */
/* ------------------------------------------------------------------ */

static std::string item_to_string(obs_data_item_t *it)
{
	switch (obs_data_item_gettype(it)) {
	case OBS_DATA_STRING:
		return obs_data_item_get_string(it);
	case OBS_DATA_NUMBER:
		if (obs_data_item_numtype(it) == OBS_DATA_NUM_INT)
			return std::to_string(obs_data_item_get_int(it));
		else {
			char b[64];
			double dv = obs_data_item_get_double(it);
			if (dv == (double)(long long)dv)
				snprintf(b, sizeof b, "%.1f", dv); // 0.0 stays "0.0"
			else
				snprintf(b, sizeof b, "%g", dv);
			return b;
		}
	case OBS_DATA_BOOLEAN:
		return obs_data_item_get_bool(it) ? "true" : "false";
	default:
		return "";
	}
}

// Friendly names for scoreboard.json keys; the raw key is always appended in
// parentheses so the list stays searchable by the names you already know.
static const char *friendly_json(const std::string &k)
{
	static const std::unordered_map<std::string, const char *> m = {
		{"hscore", "Home Score"},          {"vscore", "Visitor Score"},
		{"theDiff", "Score Difference"},   {"hname", "Home Name"},
		{"vname", "Visitor Name"},         {"period", "Period"},
		{"clock", "Clock"},                {"timer", "Shot/Play Clock"},
		{"toClock", "Timeout Clock"},      {"htol", "Home Timeouts"},
		{"vtol", "Visitor Timeouts"},      {"ballon", "Ball On"},
		{"togo", "To Go"},                 {"down", "Down"},
		{"hposs", "Home Possession"},      {"vposs", "Visitor Possession"},
		{"hsog", "Home Shots On Goal"},    {"vsog", "Visitor Shots On Goal"},
		{"hsaves", "Home Saves"},          {"vsaves", "Visitor Saves"},
		{"balls", "Balls"},                {"strikes", "Strikes"},
		{"outs", "Outs"},                  {"inning", "Inning"},
		{"atbat", "At Bat"},               {"hhits", "Home Hits"},
		{"herrs", "Home Errors"},          {"vhits", "Visitor Hits"},
		{"verrs", "Visitor Errors"},       {"hfls", "Home Team Fouls"},
		{"vfls", "Visitor Team Fouls"},    {"hstatno", "Home Stat Numbers"},
		{"hstatname", "Home Stat Names"},  {"hstatfls", "Home Stat Fouls"},
		{"hstatpts", "Home Stat Points"},  {"vstatno", "Visitor Stat Numbers"},
		{"vstatname", "Visitor Stat Names"}, {"vstatfls", "Visitor Stat Fouls"},
		{"vstatpts", "Visitor Stat Points"},
	};
	auto it = m.find(k);
	return it == m.end() ? nullptr : it->second;
}

static std::string camel_split(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		char c = s[i];
		if (c == '_') {
			o += ' ';
			continue;
		}
		if (i > 0 && std::isupper((unsigned char)c) && std::islower((unsigned char)s[i - 1]))
			o += ' ';
		o += c;
	}
	return o;
}

// Label for a top-level JSON key, or "" if there is no friendly name.
static std::string json_friendly_label(const std::string &name)
{
	if (const char *f = friendly_json(name))
		return f;

	// FinishLynx "Slot3Name" / HyTek "slot3Name" -> "Slot 3 Name"
	if (name.size() > 5 && lower(name.substr(0, 4)) == "slot" && std::isdigit((unsigned char)name[4])) {
		size_t i = 4;
		while (i < name.size() && std::isdigit((unsigned char)name[i]))
			i++;
		std::string field = name.substr(i);
		field = (field == "ReacTime") ? "Reaction Time" : camel_split(field);
		return "Slot " + name.substr(4, i - 4) + " " + field;
	}

	// HyTek: record<N><Field>, e.g. record1Person -> "Record 1 Person"
	if (name.size() > 7 && name.compare(0, 6, "record") == 0 && std::isdigit((unsigned char)name[6])) {
		size_t i = 6;
		while (i < name.size() && std::isdigit((unsigned char)name[i]))
			i++;
		return "Record " + name.substr(6, i - 6) + " " + camel_split(name.substr(i));
	}

	static const std::unordered_map<std::string, const char *> fl = {
		{"eventName", "Event Name"}, {"eventRound", "Event Round"}, {"eventHeat", "Event Heat"},
		{"Status", "Status"},         {"EventName", "Event Name"},   {"WindInformation", "Wind"},
		{"EventNo", "Event Number"},  {"RoundNo", "Round Number"},   {"HeatNo", "Heat Number"},
		{"EventRoundHeat", "Event-Round-Heat"}, {"TimingMode", "Timing Mode"},
		{"RunnerCount", "Runner Count"}, {"running_time", "Running Time"},
		{"meet_record", "Meet Record"}, {"message", "Message"},
	};
	if (auto it = fl.find(name); it != fl.end())
		return it->second;

	// Atha-Group football stats.json: h<stat> / v<stat> / prev<stat>
	static const std::unordered_map<std::string, const char *> fb = {
		{"passing", "Passing"},   {"rushing", "Rushing"},     {"total", "Total Offense"},
		{"rushavg", "Rush Avg"},  {"passavg", "Pass Avg"},    {"cai", "Comp-Att-Int"},
		{"posstime", "Possession Time"}, {"1st", "1st Downs"}, {"kickret", "Kick Returns"},
		{"puntret", "Punt Returns"}, {"pen", "Penalties"},    {"intyds", "Interception Yards"},
		{"tfl", "Tackles For Loss"},
	};
	static const std::unordered_map<std::string, const char *> prev = {
		{"team", "Team"},           {"teamname", "Team Name"},   {"passplays", "Pass Plays"},
		{"rushplays", "Rush Plays"}, {"totalplays", "Total Plays"}, {"time", "Time"},
		{"result", "Result"},       {"start", "Start"},          {"end", "End"},
		{"startspot", "Start Spot"}, {"endspot", "End Spot"},
	};
	if (name.compare(0, 4, "prev") == 0) {
		std::string rest = name.substr(4);
		if (auto it = prev.find(rest); it != prev.end())
			return std::string("Previous Drive ") + it->second;
		if (auto it = fb.find(rest); it != fb.end())
			return std::string("Previous Drive ") + it->second;
	} else if (!name.empty() && (name[0] == 'h' || name[0] == 'v')) {
		if (auto it = fb.find(name.substr(1)); it != fb.end())
			return std::string(name[0] == 'h' ? "Home " : "Visitor ") + it->second;
	}
	return "";
}

static void flatten_json(obs_data_t *d, const std::string &key, const std::string &label,
			 std::vector<Entry> &out)
{
	for (obs_data_item_t *it = obs_data_first(d); it; obs_data_item_next(&it)) {
		if (out.size() >= kMaxEntries)
			return;
		const char *n = obs_data_item_get_name(it);
		std::string name = n ? n : "";
		std::string k = name.empty() ? key : join(key, name, "/");
		std::string l = name.empty() ? label : join(label, name, " ");

		switch (obs_data_item_gettype(it)) {
		case OBS_DATA_OBJECT: {
			obs_data_t *o = obs_data_item_get_obj(it);
			if (o) {
				flatten_json(o, k, l, out);
				obs_data_release(o);
			}
			break;
		}
		case OBS_DATA_ARRAY: {
			obs_data_array_t *a = obs_data_item_get_array(it);
			if (a) {
				size_t c = obs_data_array_count(a);
				for (size_t i = 0; i < c; i++) {
					obs_data_t *o = obs_data_array_item(a, i);
					if (o) {
						std::string idx = std::to_string(i + 1);
						flatten_json(o, k + "[" + idx + "]", l + " " + idx, out);
						obs_data_release(o);
					}
				}
				obs_data_array_release(a);
			}
			break;
		}
		default: {
			std::string v = item_to_string(it);
			if (l == name) {
				std::string fl = json_friendly_label(name);
				if (!fl.empty())
					l = fl + " (" + name + ")";
			}
			out.push_back({k, l, v});
			// multi-line values (e.g. hstatname) also get one entry per line
			if (v.find('\n') != std::string::npos) {
				size_t start = 0;
				int ln = 1;
				while (start <= v.size()) {
					size_t e = v.find('\n', start);
					if (e == std::string::npos)
						e = v.size();
					std::string line = v.substr(start, e - start);
					if (!line.empty() && line.back() == '\r')
						line.pop_back();
					out.push_back({k + "#" + std::to_string(ln), l + " - Line " + std::to_string(ln), line});
					ln++;
					start = e + 1;
				}
			}
			break;
		}
		}
	}
}

/* ------------------------------------------------------------------ */
/* Minimal XML parser (StatCrew files are plain, well-formed XML)      */
/* ------------------------------------------------------------------ */

struct XNode {
	std::string name;
	std::string text;
	std::vector<std::pair<std::string, std::string>> attrs;
	std::vector<XNode> kids;
};

static std::string xml_decode(const std::string &s)
{
	if (s.find('&') == std::string::npos)
		return s;
	std::string o;
	o.reserve(s.size());
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] == '&') {
			size_t j = s.find(';', i);
			if (j != std::string::npos && j - i <= 8) {
				std::string e = s.substr(i + 1, j - i - 1);
				if (e == "amp") { o += '&'; i = j; continue; }
				if (e == "lt") { o += '<'; i = j; continue; }
				if (e == "gt") { o += '>'; i = j; continue; }
				if (e == "quot") { o += '"'; i = j; continue; }
				if (e == "apos") { o += '\''; i = j; continue; }
				if (!e.empty() && e[0] == '#') {
					long cp = (e.size() > 1 && (e[1] == 'x' || e[1] == 'X'))
							  ? strtol(e.c_str() + 2, nullptr, 16)
							  : strtol(e.c_str() + 1, nullptr, 10);
					if (cp > 0 && cp < 0x80) {
						o += (char)cp;
						i = j;
						continue;
					}
					if (cp >= 0x80 && cp < 0x800) {
						o += (char)(0xC0 | (cp >> 6));
						o += (char)(0x80 | (cp & 0x3F));
						i = j;
						continue;
					}
					if (cp >= 0x800 && cp < 0x10000) {
						o += (char)(0xE0 | (cp >> 12));
						o += (char)(0x80 | ((cp >> 6) & 0x3F));
						o += (char)(0x80 | (cp & 0x3F));
						i = j;
						continue;
					}
				}
			}
		}
		o += s[i];
	}
	return o;
}

static bool xml_parse(const std::string &s, XNode &root)
{
	XNode doc;
	std::vector<XNode *> stack{&doc};
	const size_t n = s.size();
	size_t i = 0;

	while (i < n) {
		if (s[i] != '<') {
			size_t j = s.find('<', i);
			if (j == std::string::npos)
				j = n;
			if (stack.size() > 1)
				stack.back()->text += xml_decode(s.substr(i, j - i));
			i = j;
			continue;
		}
		if (s.compare(i, 4, "<!--") == 0) {
			size_t j = s.find("-->", i + 4);
			if (j == std::string::npos)
				return false;
			i = j + 3;
			continue;
		}
		if (s.compare(i, 9, "<![CDATA[") == 0) {
			size_t j = s.find("]]>", i + 9);
			if (j == std::string::npos)
				return false;
			if (stack.size() > 1)
				stack.back()->text += s.substr(i + 9, j - i - 9);
			i = j + 3;
			continue;
		}
		if (s.compare(i, 2, "<?") == 0) {
			size_t j = s.find("?>", i + 2);
			if (j == std::string::npos)
				return false;
			i = j + 2;
			continue;
		}
		if (s.compare(i, 2, "<!") == 0) { // DOCTYPE etc.
			size_t j = s.find('>', i);
			if (j == std::string::npos)
				return false;
			i = j + 1;
			continue;
		}
		if (i + 1 < n && s[i + 1] == '/') {
			size_t j = s.find('>', i);
			if (j == std::string::npos || stack.size() <= 1)
				return false;
			stack.pop_back();
			i = j + 1;
			continue;
		}

		// start tag
		i++;
		XNode node;
		while (i < n && !std::isspace((unsigned char)s[i]) && s[i] != '/' && s[i] != '>')
			node.name += s[i++];
		bool selfclose = false, closed = false;
		while (i < n && !closed) {
			while (i < n && std::isspace((unsigned char)s[i]))
				i++;
			if (i >= n)
				return false;
			if (s[i] == '>') {
				i++;
				closed = true;
			} else if (s[i] == '/') {
				selfclose = true;
				i++;
			} else {
				std::string an, av;
				while (i < n && s[i] != '=' && s[i] != '>' && s[i] != '/' &&
				       !std::isspace((unsigned char)s[i]))
					an += s[i++];
				while (i < n && std::isspace((unsigned char)s[i]))
					i++;
				if (i < n && s[i] == '=') {
					i++;
					while (i < n && std::isspace((unsigned char)s[i]))
						i++;
					if (i < n && (s[i] == '"' || s[i] == '\'')) {
						char q = s[i++];
						size_t j = s.find(q, i);
						if (j == std::string::npos)
							return false;
						av = xml_decode(s.substr(i, j - i));
						i = j + 1;
					}
				}
				if (!an.empty())
					node.attrs.emplace_back(an, av);
			}
		}
		if (!closed)
			return false;
		stack.back()->kids.push_back(std::move(node));
		if (!selfclose)
			stack.push_back(&stack.back()->kids.back());
	}

	if (doc.kids.empty())
		return false;
	root = std::move(doc.kids[0]);
	return true;
}

// Friendly names for common StatCrew attributes. Anything not listed keeps
// its raw attribute name, so nothing is ever hidden.
static const char *friendly(const std::string &a)
{
	static const std::unordered_map<std::string, const char *> m = {
		{"tp", "Points"},        {"pts", "Points"},       {"score", "Score"},
		{"fgm", "FG Made"},      {"fga", "FG Att"},       {"fg3m", "3PT Made"},
		{"fg3a", "3PT Att"},     {"ftm", "FT Made"},      {"fta", "FT Att"},
		{"treb", "Rebounds"},    {"oreb", "Off Rebounds"}, {"dreb", "Def Rebounds"},
		{"ast", "Assists"},      {"a", "Assists"},        {"to", "Turnovers"},
		{"stl", "Steals"},       {"blk", "Blocks"},       {"pf", "Fouls"},
		{"min", "Minutes"},      {"uni", "Number"},       {"name", "Name"},
		{"clock", "Clock"},      {"period", "Period"},    {"kills", "Kills"},
		{"errs", "Errors"},      {"digs", "Digs"},        {"g", "Goals"},
		{"sh", "Shots"},         {"sog", "Shots On Goal"}, {"sv", "Saves"},
		{"fgm3", "3PT Made"},    {"fga3", "3PT Att"},     {"fgpct", "FG %"},
		{"fg3pct", "3PT %"},     {"ftpct", "FT %"},       {"tf", "Technical Fouls"},
		{"dq", "Disqualified"},  {"oncourt", "On Court"}, {"pos", "Position"},
		{"class", "Class"},      {"gp", "Games Played"},  {"gs", "Games Started"},
		{"prd", "Period"},       {"pts_paint", "Points In Paint"}, {"pts_to", "Points Off TO"},
		{"pts_fastb", "Fast Break Points"}, {"pts_bench", "Bench Points"},
		{"pts_ch2", "2nd Chance Points"},   {"running", "Clock Running"},
	};
	auto it = m.find(a);
	return it == m.end() ? nullptr : it->second;
}

static std::string xattr(const XNode &n, const char *name)
{
	for (const auto &a : n.attrs)
		if (a.first == name)
			return a.second;
	return "";
}

static void flatten_xml(const XNode &nd, const std::string &key, const std::string &label,
			std::vector<Entry> &out)
{
	for (const auto &a : nd.attrs) {
		if (out.size() >= kMaxEntries)
			return;
		const char *f = friendly(a.first);
		out.push_back({join(key, "@" + a.first, "/"), join(label, f ? f : a.first, " "), a.second});
	}

	if (nd.kids.empty()) {
		std::string t = trim(nd.text);
		if (!t.empty())
			out.push_back({join(key, "#text", "/"), join(label, "Value", " "), t});
	}

	std::unordered_map<std::string, int> total, seen;
	for (const auto &k : nd.kids)
		total[k.name]++;

	// "In-Game Player N" = players flagged oncourt="Y", in roster order
	if (nd.name == "team") {
		int n = 0;
		for (const auto &k : nd.kids) {
			if (k.name != "player" || xattr(k, "oncourt") != "Y")
				continue;
			n++;
			std::string lab = "In-Game Player " + std::to_string(n);
			std::string pn = xattr(k, "name");
			if (!pn.empty())
				lab += " (" + pn + ")";
			flatten_xml(k, join(key, "ingame[" + std::to_string(n) + "]", "/"), join(label, lab, " "), out);
		}
	}

	for (const auto &k : nd.kids) {
		if (k.name == "plays") // play-by-play: hundreds of rows, skipped
			continue;
		int idx = ++seen[k.name];
		std::string seg = k.name, lab = capitalize(k.name);

		if (k.name == "team" && (xattr(k, "vh") == "H" || xattr(k, "vh") == "V")) {
			bool home = xattr(k, "vh") == "H";
			seg = home ? "team[H]" : "team[V]";
			lab = home ? "Home" : "Visitor";
		} else if (total[k.name] > 1) {
			seg = k.name + "[" + std::to_string(idx) + "]";
			lab += " " + std::to_string(idx);
		}
		if (k.name == "stats") // keep labels short: "Home In-Game Player 1 (X) Points"
			lab = "";
		if ((k.name == "statsbyprd" || k.name == "lineprd") && !xattr(k, "prd").empty())
			lab = "Period " + xattr(k, "prd");
		if (k.name == "player") {
			std::string pn = xattr(k, "name");
			if (!pn.empty())
				lab += " (" + pn + ")";
		}
		flatten_xml(k, join(key, seg, "/"), join(label, lab, " "), out);
	}
}

/* ------------------------------------------------------------------ */
/* Load a source file into entries                                     */
/* ------------------------------------------------------------------ */

// Player name format (set in Tools menu): 0 "Last, First" (as in file),
// 1 "First Last", 2 "F. Last", 3 "Last"
static std::atomic<int> g_name_fmt{0};

static std::string format_name(const std::string &raw, int fmt)
{
	if (fmt <= 0 || fmt > 3)
		return raw;
	size_t c = raw.find(',');
	if (c == std::string::npos)
		return raw; // no comma: not a "Last, First" name, leave alone
	std::string last = trim(raw.substr(0, c));
	std::string first = trim(raw.substr(c + 1));
	switch (fmt) {
	case 1:
		return first.empty() ? last : first + " " + last;
	case 2: {
		if (first.empty())
			return last;
		size_t n = 1; // first UTF-8 character
		while (n < first.size() && ((unsigned char)first[n] & 0xC0) == 0x80)
			n++;
		return first.substr(0, n) + ". " + last;
	}
	default:
		return last;
	}
}

static void apply_name_format(std::vector<Entry> &es)
{
	int fmt = g_name_fmt.load();
	if (fmt <= 0)
		return;
	for (auto &e : es) {
		bool is_name = e.key.size() > 6 && e.key.compare(e.key.size() - 6, 6, "/@name") == 0;
		bool is_player = e.key.find("/player[") != std::string::npos || e.key.find("/ingame[") != std::string::npos;
		if (is_name && is_player)
			e.value = format_name(e.value, fmt);
	}
}

static bool load_entries(const std::string &folder, const std::string &srcid, std::vector<Entry> &out)
{
	out.clear();
	const SrcDef *sd = find_src(srcid);
	if (!sd || folder.empty())
		return false;

	std::string data;
	if (!read_file(fs::u8path(folder) / sd->file, data) || data.empty())
		return false;

	if (std::string(sd->file).find(".json") != std::string::npos) {
		obs_data_t *j = obs_data_create_from_json(data.c_str());
		if (!j)
			return false;
		flatten_json(j, "", "", out);
		obs_data_release(j);

		if (srcid == "hytek") {
			// Always offer slots 1-10 and records 1-4, even when the file has blanks or omits them.
			static const char *slot_fields[] = {"Lane", "Name", "Team", "Result", "Place"};
			static const char *rec_fields[] = {"Name", "Result", "Person"};
			std::unordered_set<std::string> have;
			for (const auto &e : out)
				have.insert(e.key);
			for (int i = 1; i <= 10; i++)
				for (const char *f : slot_fields) {
					std::string k = "slot" + std::to_string(i) + f;
					if (!have.count(k))
						out.push_back({k, json_friendly_label(k) + " (" + k + ")", ""});
				}
			for (int i = 1; i <= 4; i++)
				for (const char *f : rec_fields) {
					std::string k = "record" + std::to_string(i) + f;
					if (!have.count(k))
						out.push_back({k, json_friendly_label(k) + " (" + k + ")", ""});
				}
		}

		if (srcid == "fl") {
			// FinishLynx supports up to 10 lanes: always offer Slot1..Slot10,
			// even when the current file has fewer (they read as blank).
			static const char *fields[] = {"Place", "Lane", "ID", "Name", "Team", "Time",
						       "DeltaTime", "CumSplitTime", "LastSplitTime", "LapsToGo",
						       "License", "ReacTime", "Speed", "Pace", "BestSplit"};
			std::unordered_set<std::string> have;
			for (const auto &e : out)
				have.insert(e.key);
			for (int i = 1; i <= 10; i++) {
				for (const char *f : fields) {
					std::string k = "Slot" + std::to_string(i) + f;
					if (have.count(k))
						continue;
					out.push_back({k, json_friendly_label(k) + " (" + k + ")", ""});
				}
			}
		}
		return true;
	}

	XNode root;
	if (!xml_parse(data, root))
		return false;
	flatten_xml(root, "", "", out);
	apply_name_format(out);
	return true;
}

/* ------------------------------------------------------------------ */
/* Global settings: data folder (set from Tools menu)                  */
/* ------------------------------------------------------------------ */

static std::mutex g_mx;
static std::string g_folder;
static std::atomic<uint64_t> g_gen{1}; // bumps whenever the folder changes

static std::string get_folder()
{
	std::lock_guard<std::mutex> l(g_mx);
	return g_folder;
}

static void save_config()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	char *path = obs_module_config_path("config.json");
	if (!path)
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "folder", get_folder().c_str());
	obs_data_set_int(d, "name_format", g_name_fmt.load());
	obs_data_save_json_safe(d, path, "tmp", "bak");
	obs_data_release(d);
	bfree(path);
}

static void load_config()
{
	char *path = obs_module_config_path("config.json");
	if (!path)
		return;
	obs_data_t *d = obs_data_create_from_json_file(path);
	if (d) {
		std::lock_guard<std::mutex> l(g_mx);
		g_folder = obs_data_get_string(d, "folder");
		long long nf = obs_data_get_int(d, "name_format");
		g_name_fmt = (nf >= 0 && nf <= 3) ? (int)nf : 0;
		obs_data_release(d);
	}
	bfree(path);
}

static void set_folder(const std::string &f)
{
	{
		std::lock_guard<std::mutex> l(g_mx);
		g_folder = f;
	}
	g_gen++;
	save_config();
}

static void set_name_format(int fmt)
{
	g_name_fmt = fmt;
	g_gen++; // forces every source to re-read with the new format
	save_config();
}

static void open_settings_cb(void *)
{
	QWidget *parent = (QWidget *)obs_frontend_get_main_window();
	QDialog dlg(parent);
	dlg.setWindowTitle("AGI Scoreboard Interface");
	dlg.setMinimumWidth(560);

	auto *form = new QFormLayout(&dlg);

	auto *folderEdit = new QLineEdit(QString::fromUtf8(get_folder().c_str()), &dlg);
	auto *browse = new QPushButton("Browse...", &dlg);
	auto *row = new QHBoxLayout();
	row->addWidget(folderEdit, 1);
	row->addWidget(browse);
	form->addRow("Data folder:", row);

	auto *note = new QLabel("Looks for scoreboard.json, bbgame.xml, sogame.xml, vbgame.xml, fbgame.xml, "
				"hkgame.xml, results.json, stats.json, hytek.json and abbreviations.json in this folder.",
				&dlg);
	note->setWordWrap(true);
	form->addRow(note);

	auto *fmt = new QComboBox(&dlg);
	fmt->addItems(QStringList() << "Lastname, Firstname   (Murphy, Carson)  - as in the file"
				    << "Firstname Lastname   (Carson Murphy)"
				    << "F. Lastname   (C. Murphy)"
				    << "Lastname   (Murphy)");
	fmt->setCurrentIndex(g_name_fmt.load());
	form->addRow("StatCrew player names:", fmt);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	form->addRow(buttons);

	QObject::connect(browse, &QPushButton::clicked, &dlg, [&]() {
		QString d = QFileDialog::getExistingDirectory(&dlg, "Select the data folder", folderEdit->text());
		if (!d.isEmpty())
			folderEdit->setText(QDir::toNativeSeparators(d));
	});
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

	if (dlg.exec() != QDialog::Accepted)
		return;

	std::string folder = folderEdit->text().trimmed().toUtf8().constData();
	int f = fmt->currentIndex();
	if (f != g_name_fmt.load())
		set_name_format(f);
	if (folder != get_folder())
		set_folder(folder);
}

/* ------------------------------------------------------------------ */
/* Shared file cache. A background thread watches the data files,      */
/* parses them when they change and publishes a ready-to-read          */
/* snapshot, so the video thread never touches the disk or a parser.   */
/* ------------------------------------------------------------------ */

static const int kNumSources = (int)(sizeof(kSources) / sizeof(kSources[0]));

static int src_index(const std::string &id)
{
	for (int i = 0; i < kNumSources; i++)
		if (id == kSources[i].id)
			return i;
	return -1;
}

static std::string upper_ascii(std::string s)
{
	for (auto &c : s)
		c = (char)std::toupper((unsigned char)c);
	return s;
}

typedef std::unordered_map<std::string, std::string> ValueMap;

struct FileCache {
	// guarded by g_cache_mx
	std::shared_ptr<const ValueMap> values;
	bool ok = false;
	uint64_t version = 0;
	uint64_t folder_gen = 0;
	// set by users of the cache, read by the worker (only watched files are polled)
	std::atomic<uint64_t> last_used{0};
	// worker thread only
	fs::file_time_type mtime;
	uintmax_t size = 0;
	bool have_stamp = false;
};

static std::mutex g_cache_mx;
static FileCache g_cache[16];
static FileCache g_abbr; // abbreviations.json: {"BER":"Berea","HAR":"Harnagy"}

typedef std::function<bool(const std::string &, ValueMap &)> LoadFn;

static void check_file(FileCache &c, const char *file, const LoadFn &load)
{
	uint64_t gen = g_gen.load();
	std::string folder = get_folder();
	bool gen_changed;
	{
		std::lock_guard<std::mutex> l(g_cache_mx);
		gen_changed = gen != c.folder_gen;
	}

	std::error_code ec1, ec2;
	fs::path p = fs::u8path(folder) / file;
	auto mt = fs::last_write_time(p, ec1);
	auto sz = fs::file_size(p, ec2);

	if (folder.empty() || ec1 || ec2) {
		std::lock_guard<std::mutex> l(g_cache_mx);
		if (c.ok || gen_changed) {
			c.ok = false;
			c.values.reset();
			c.version++;
		}
		c.folder_gen = gen;
		c.have_stamp = false;
		return;
	}

	if (!gen_changed && c.have_stamp && mt == c.mtime && sz == c.size)
		return; // unchanged

	auto m = std::make_shared<ValueMap>();
	if (load(folder, *m)) {
		c.mtime = mt;
		c.size = sz;
		c.have_stamp = true;
		std::lock_guard<std::mutex> l(g_cache_mx);
		c.values = std::move(m);
		c.ok = true;
		c.version++;
		c.folder_gen = gen;
	} else {
		// unreadable or half-written: retry on the next pass
		c.have_stamp = false;
		if (gen_changed) {
			std::lock_guard<std::mutex> l(g_cache_mx);
			c.ok = false;
			c.values.reset();
			c.version++;
			c.folder_gen = gen;
		}
	}
}

static bool load_abbr(const std::string &folder, ValueMap &m)
{
	std::string data;
	if (!read_file(fs::u8path(folder) / "abbreviations.json", data) || data.empty())
		return false;
	obs_data_t *j = obs_data_create_from_json(data.c_str());
	if (!j)
		return false;
	for (obs_data_item_t *it = obs_data_first(j); it; obs_data_item_next(&it)) {
		if (obs_data_item_gettype(it) != OBS_DATA_STRING)
			continue;
		const char *k = obs_data_item_get_name(it);
		if (k && *k)
			m[upper_ascii(trim(k))] = trim(obs_data_item_get_string(it));
	}
	obs_data_release(j);
	return true;
}

static std::atomic<bool> g_stop{false};
static std::thread g_worker;

static bool recently_used(const FileCache &c, uint64_t now)
{
	uint64_t u = c.last_used.load();
	return u != 0 && (int64_t)(now - u) < 3000000000LL; // watched while used in the last 3 s
}

static void worker_main()
{
	std::vector<LoadFn> loaders;
	for (int i = 0; i < kNumSources; i++) {
		loaders.push_back([i](const std::string &folder, ValueMap &m) {
			std::vector<Entry> es;
			if (!load_entries(folder, kSources[i].id, es))
				return false;
			m.reserve(es.size());
			for (auto &e : es)
				m.emplace(std::move(e.key), std::move(e.value));
			return true;
		});
	}

	while (!g_stop.load()) {
		uint64_t now = os_gettime_ns();
		for (int i = 0; i < kNumSources; i++)
			if (recently_used(g_cache[i], now))
				check_file(g_cache[i], kSources[i].file, loaders[i]);
		if (recently_used(g_abbr, now))
			check_file(g_abbr, "abbreviations.json", load_abbr);
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
}

static uint64_t cache_version(int idx)
{
	g_cache[idx].last_used = os_gettime_ns();
	std::lock_guard<std::mutex> l(g_cache_mx);
	return g_cache[idx].version;
}

static bool cache_lookup(int idx, const std::string &key, std::string &out)
{
	std::lock_guard<std::mutex> l(g_cache_mx);
	auto &c = g_cache[idx];
	if (!c.ok || !c.values)
		return false;
	auto it = c.values->find(key);
	if (it == c.values->end())
		return false;
	out = it->second;
	return true;
}

static uint64_t abbr_version()
{
	g_abbr.last_used = os_gettime_ns();
	std::lock_guard<std::mutex> l(g_cache_mx);
	return g_abbr.version;
}

static bool abbr_lookup(const std::string &abbr, std::string &name)
{
	std::lock_guard<std::mutex> l(g_cache_mx);
	if (!g_abbr.ok || !g_abbr.values)
		return false;
	auto it = g_abbr.values->find(upper_ascii(abbr));
	if (it == g_abbr.values->end() || it->second.empty())
		return false;
	name = it->second;
	return true;
}

/* ------------------------------------------------------------------ */
/* Transitions (fade / scroll / flip / blink / highlight)              */
/* ------------------------------------------------------------------ */

enum { TR_NONE = 0, TR_FADE, TR_SCROLL, TR_FLIP, TR_BLINK, TR_HIGHLIGHT };

// Small effect: draws a texture multiplied by a color (used for fades).
static const char kMultEffect[] = R"(
uniform float4x4 ViewProj;
uniform texture2d image;
uniform float4 mult;
sampler_state def_sampler {
	Filter   = Linear;
	AddressU = Clamp;
	AddressV = Clamp;
};
struct VertData {
	float4 pos : POSITION;
	float2 uv  : TEXCOORD0;
};
VertData VSDraw(VertData v_in)
{
	VertData v_out;
	v_out.pos = mul(float4(v_in.pos.xyz, 1.0), ViewProj);
	v_out.uv  = v_in.uv;
	return v_out;
}
float4 PSDraw(VertData v_in) : TARGET
{
	return image.Sample(def_sampler, v_in.uv) * mult;
}
technique Draw {
	pass {
		vertex_shader = VSDraw(v_in);
		pixel_shader  = PSDraw(v_in);
	}
}
)";

static gs_effect_t *g_mult_effect = nullptr;

// Must be called from the graphics thread.
static gs_effect_t *get_mult_effect()
{
	if (!g_mult_effect) {
		char *err = nullptr;
		g_mult_effect = gs_effect_create(kMultEffect, "scoreboard_text_mult", &err);
		if (!g_mult_effect)
			blog(LOG_ERROR, "[scoreboard-text] transition effect failed: %s", err ? err : "unknown");
		if (err)
			bfree(err);
	}
	return g_mult_effect;
}

struct Trans {
	gs_texrender_t *old_tr = nullptr;
	gs_texrender_t *new_tr = nullptr;
	gs_texrender_t *comp_tr = nullptr;
	gs_texture_t *old_tex = nullptr;
	gs_texture_t *new_tex = nullptr;
	uint32_t ow = 0, oh = 0, nw = 0, nh = 0;
	bool active = false;
	int kind = TR_FADE; // transition type of the running animation
	uint64_t start = 0;
};

// Renders a source into a transparent texture (premultiplied alpha).
static gs_texture_t *capture(gs_texrender_t *&tr, obs_source_t *src, uint32_t &w, uint32_t &h)
{
	w = obs_source_get_width(src);
	h = obs_source_get_height(src);
	if (!w || !h)
		return nullptr;
	if (!tr)
		tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(tr);
	if (!gs_texrender_begin(tr, w, h))
		return nullptr;
	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(src);
	gs_blend_state_pop();
	gs_texrender_end(tr);
	return gs_texrender_get_texture(tr);
}

// Draws a premultiplied texture at (x,y), vertically scaled by sy around cy, with opacity a.
static void draw_tex(gs_effect_t *ef, gs_texture_t *tex, uint32_t w, uint32_t h, float x, float y, float sy,
		     float cy, float a)
{
	if (!tex || !w || !h || a <= 0.0f)
		return;
	gs_eparam_t *pi = gs_effect_get_param_by_name(ef, "image");
	gs_eparam_t *pm = gs_effect_get_param_by_name(ef, "mult");
	vec4 m;
	vec4_set(&m, a, a, a, a);
	gs_effect_set_texture(pi, tex);
	gs_effect_set_vec4(pm, &m);
	gs_matrix_push();
	gs_matrix_translate3f(0.0f, cy, 0.0f);
	gs_matrix_scale3f(1.0f, sy, 1.0f);
	gs_matrix_translate3f(x, y - cy, 0.0f);
	while (gs_effect_loop(ef, "Draw"))
		gs_draw_sprite(tex, 0, w, h);
	gs_matrix_pop();
}

static void draw_solid(uint32_t w, uint32_t h, uint32_t abgr, float fade)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	if (!solid)
		return;
	float r = (float)(abgr & 0xFF) / 255.0f;
	float g = (float)((abgr >> 8) & 0xFF) / 255.0f;
	float b = (float)((abgr >> 16) & 0xFF) / 255.0f;
	float a = ((float)((abgr >> 24) & 0xFF) / 255.0f) * fade;
	vec4 c;
	vec4_set(&c, r * a, g * a, b * a, a); // premultiplied
	gs_eparam_t *pc = gs_effect_get_param_by_name(solid, "color");
	gs_effect_set_vec4(pc, &c);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(nullptr, 0, w, h);
}

/* ------------------------------------------------------------------ */
/* Source implementation                                               */
/* ------------------------------------------------------------------ */

struct Cfg {
	std::string src, key, prefix, suffix, fallback;
	std::string backup_key; // image sources: element tried when no image matches the main one
	std::string image_folder, fallback_image;
	bool upper = false;
	bool trim_ws = true;
	int transition = TR_NONE;
	int ms = 400;
	int from_blank = -1; // transition used when the previous value was blank (-1 = same as normal)
	int halign = 1; // transition layout when old/new sizes differ: 0 left, 1 center, 2 right
	int valign = 1; // 0 top, 1 middle, 2 bottom
	uint32_t hl_color = 0xFF00FFFF; // ABGR: opaque yellow
};

struct st_data {
	obs_source_t *self = nullptr;
	obs_source_t *inner = nullptr;
	obs_data_t *inner_settings = nullptr; // text sources only
	const char *inner_id = nullptr;
	bool is_image = false;

	// Settings written by the UI thread, picked up by the graphics thread.
	std::mutex mx;
	Cfg cfg_next;
	bool cfg_dirty = false;
	obs_data_t *next_inner_settings = nullptr;

	// Graphics-thread state.
	Cfg cfg;
	int seen_idx = -1;
	uint64_t seen_ver = 0;
	uint64_t seen_abbr = 0;
	int waited = 0; // frames this source has been held back by the update budget
	std::string shown;
	bool primed = false;
	bool pushed_once = false;
	bool warmed = false;
	bool pending = false;
	std::string pending_text;
	int pending_kind = TR_NONE;
	Trans tr;
};

static const char *find_text_id()
{
	static const char *cands[] = {"text_gdiplus_v3", "text_gdiplus_v2", "text_gdiplus",
				      "text_ft2_source_v2", "text_ft2_source"};
	for (const char *c : cands) {
		const char *id;
		for (size_t i = 0; obs_enum_source_types(i, &id); i++)
			if (!strcmp(id, c))
				return c;
	}
	return nullptr;
}

// Image file for a value: <folder>/<value>.<ext>
static std::string find_image(const std::string &folder, const std::string &value)
{
	if (folder.empty() || value.empty())
		return "";
	std::string name;
	for (char c : value)
		name += (std::strchr("<>:\"/\\|?*", c) || (unsigned char)c < 32) ? '_' : c;
	name = trim(name);
	if (name.empty())
		return "";

	static const char *exts[] = {"png", "jpg", "jpeg", "webp", "gif", "bmp", "svg", "tga"};
	fs::path base = fs::u8path(folder);
	std::error_code ec;
	for (const std::string &variant : {name, lower(name)}) {
		for (const char *ext : exts) {
			fs::path p = base / fs::u8path(variant + "." + ext);
			if (fs::is_regular_file(p, ec))
				return p.u8string();
		}
	}
	return "";
}

static void push_value(st_data *d, const std::string &v)
{
	if (!d->inner)
		return;
	d->pushed_once = true;
	if (d->is_image) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "file", v.c_str());
		obs_source_update(d->inner, s);
		obs_data_release(s);
	} else {
		if (!d->inner_settings)
			return;
		obs_data_set_string(d->inner_settings, "text", v.c_str());
		obs_source_update(d->inner, d->inner_settings);
	}
	d->shown = v;
}

// Total time per frame that sources may spend re-rendering their content.
// Anything beyond it waits for the next frame (at most a few frames), so many
// changing elements spread out smoothly instead of stalling a single frame.
static const uint64_t kBudgetNs = 3000000;
static uint64_t g_budget_frame = 0;
static uint64_t g_budget_used = 0;

static bool budget_ok(const st_data *d)
{
	uint64_t f = obs_get_video_frame_time();
	if (f != g_budget_frame) {
		g_budget_frame = f;
		g_budget_used = 0;
	}
	return g_budget_used < kBudgetNs || d->waited >= 4;
}

static void budget_spend(uint64_t ns)
{
	g_budget_used += ns;
}

// Relay team values look like "HAR A" .. "HAR D": returns "HAR".
static std::string relay_team(const std::string &value)
{
	std::string v = trim(value);
	if (v.size() < 3)
		return "";
	char letter = (char)std::toupper((unsigned char)v.back());
	char sep = v[v.size() - 2];
	if ((sep == ' ' || sep == '\t') && letter >= 'A' && letter <= 'D')
		return trim(v.substr(0, v.size() - 2));
	return "";
}

// Graphics thread only.
static void refresh(st_data *d, bool force)
{
	const Cfg &c = d->cfg;
	std::string value;
	bool found = false; // the element exists in the data
	uint64_t ver = 0, av = 0;

	int idx = src_index(c.src);
	bool have_idx = idx >= 0 && !c.key.empty();
	if (have_idx) {
		ver = cache_version(idx);
		av = d->is_image ? abbr_version() : 0;
		if (!force && idx == d->seen_idx && ver == d->seen_ver && av == d->seen_abbr)
			return; // nothing changed since last frame
		found = cache_lookup(idx, c.key, value);
	}

	bool got = found;
	if (got && c.trim_ws)
		value = trim(value);
	if (got && value.empty())
		got = false; // blank value: use the fallback

	std::string out;
	if (d->is_image) {
		// Relay teams "HAR A".."HAR D": HAR is looked up in abbreviations.json
		// ("HAR":"Harnagy") -> Harnagy.png, then HAR.png, then the full value.
		auto resolve = [&](std::string v) -> std::string {
			if (c.trim_ws)
				v = trim(v);
			if (v.empty())
				return "";
			std::vector<std::string> cands;
			std::string abbr = relay_team(v), name;
			if (!abbr.empty()) {
				if (abbr_lookup(abbr, name))
					cands.push_back(name);
				cands.push_back(abbr);
			}
			else if (abbr_lookup(v, name))
				cands.push_back(name); // plain abbreviation, e.g. HyTek team "HAR" -> Harnagy.png
			cands.push_back(v);
			for (const auto &cand : cands) {
				std::string f = find_image(c.image_folder, cand);
				if (!f.empty())
					return f;
			}
			return "";
		};

		if (got)
			out = resolve(value);

		// Backup element (e.g. relays put the team name in the last-name field).
		if (out.empty() && have_idx && !c.backup_key.empty()) {
			std::string bv;
			if (cache_lookup(idx, c.backup_key, bv)) {
				found = true;
				out = resolve(bv);
			}
		}
		if (out.empty())
			out = c.fallback_image;
	} else if (!got) {
		out = c.fallback;
	} else {
		if (c.upper)
			for (auto &ch : value)
				ch = (char)std::toupper((unsigned char)ch);
		out = c.prefix + value + c.suffix;
	}

	auto record_seen = [&]() {
		if (have_idx) {
			d->seen_idx = idx;
			d->seen_ver = ver;
			d->seen_abbr = av;
		}
	};

	bool has_target = d->pending || d->pushed_once;
	const std::string &target = d->pending ? d->pending_text : d->shown;
	if (!force && has_target && out == target) {
		d->primed = found;
		record_seen();
		return; // same content already showing
	}

	// Too much re-rendering this frame: try again next frame.
	if (!force && !budget_ok(d)) {
		d->waited++;
		return;
	}
	d->waited = 0;
	record_seen();

	// Which transition? A different one can be used when blank content gets text.
	int kind = c.transition;
	bool prev_blank = trim(target).empty();
	bool now_blank = trim(out).empty();
	if (prev_blank && !now_blank && c.from_blank >= 0)
		kind = c.from_blank;

	// Settings edits, missing data, first value, or no transition: switch immediately.
	if (force || !d->primed || !found || kind == TR_NONE) {
		uint64_t t0 = os_gettime_ns();
		d->pending = false;
		d->tr.active = false;
		push_value(d, out);
		d->primed = found;
		budget_spend(os_gettime_ns() - t0);
		return;
	}

	d->pending = true;
	d->pending_text = out;
	d->pending_kind = kind;
	budget_spend(1000000); // a transition costs about a re-render
}

// Render thread: snapshot the old look, apply the new value, snapshot again.
static void begin_swap(st_data *d)
{
	d->pending = false;
	if (d->pending_text == d->shown)
		return;
	Trans &t = d->tr;
	if (!get_mult_effect()) {
		push_value(d, d->pending_text);
		return;
	}
	t.old_tex = capture(t.old_tr, d->inner, t.ow, t.oh);
	push_value(d, d->pending_text);
	t.new_tex = capture(t.new_tr, d->inner, t.nw, t.nh);
	t.kind = d->pending_kind;
	t.start = os_gettime_ns();
	t.active = true;
}

static float ease_out(float p)
{
	float q = 1.0f - p;
	return 1.0f - q * q * q;
}

static float smooth(float p)
{
	return p * p * (3.0f - 2.0f * p);
}

// Returns false when the transition is finished (or can't run).
static bool render_transition(st_data *d)
{
	Trans &t = d->tr;
	gs_effect_t *ef = get_mult_effect();

	// Re-capture the new look every frame: some text sources only finish
	// drawing their new text on their first render after an update.
	t.new_tex = capture(t.new_tr, d->inner, t.nw, t.nh);

	uint32_t W = std::max(t.ow, t.nw), H = std::max(t.oh, t.nh);
	// Blink has a fixed timeline (see below); the others use the duration setting.
	const float kBlinkTotalMs = 3500.0f;
	float dur = (t.kind == TR_BLINK) ? kBlinkTotalMs : (float)std::max(50, d->cfg.ms);
	float elapsed_ms = (float)((double)(os_gettime_ns() - t.start) / 1000000.0);
	float p = elapsed_ms / dur;
	if (!ef || !W || !H) {
		t.active = false;
		return false;
	}
	// OBS positions the item using the size we reported at the start of the frame,
	// so draw the finished state one more time at the transition canvas size and
	// only then hand over to the plain render (whose size is reported next frame).
	const bool last = p >= 1.0f;
	if (last)
		p = 1.0f;

	if (!t.comp_tr)
		t.comp_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(t.comp_tr);
	if (!gs_texrender_begin(t.comp_tr, W, H)) {
		t.active = false;
		return false;
	}

	vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, (float)W, 0.0f, (float)H, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);

	const float fh = (float)H, cy = (float)H * 0.5f;
	// Old and new content can differ in size; place each inside the shared W x H
	// canvas according to the alignment setting so nothing jumps sideways.
	const float hf = 0.5f * (float)std::min(std::max(d->cfg.halign, 0), 2);
	const float vf = 0.5f * (float)std::min(std::max(d->cfg.valign, 0), 2);
	const float oxo = (float)(W - t.ow) * hf, oyo = (float)(H - t.oh) * vf;
	const float oxn = (float)(W - t.nw) * hf, oyn = (float)(H - t.nh) * vf;

	switch (t.kind) {
	case TR_FADE: {
		float e = smooth(p);
		draw_tex(ef, t.old_tex, t.ow, t.oh, oxo, oyo, 1.0f, cy, 1.0f - e);
		draw_tex(ef, t.new_tex, t.nw, t.nh, oxn, oyn, 1.0f, cy, e);
		break;
	}
	case TR_SCROLL: { // slot reel: old rolls up and out, new rolls up from below
		float e = ease_out(p);
		draw_tex(ef, t.old_tex, t.ow, t.oh, oxo, oyo - e * fh, 1.0f, cy, 1.0f);
		draw_tex(ef, t.new_tex, t.nw, t.nh, oxn, oyn + fh - e * fh, 1.0f, cy, 1.0f);
		break;
	}
	case TR_FLIP: { // flip-board: old folds shut, new folds open
		float s = std::cos(p * 3.14159265f);
		if (s > 0.0f)
			draw_tex(ef, t.old_tex, t.ow, t.oh, oxo, oyo, std::max(s, 0.001f), cy, 1.0f);
		else
			draw_tex(ef, t.new_tex, t.nw, t.nh, oxn, oyn, std::max(-s, 0.001f), cy, 1.0f);
		break;
	}
	case TR_BLINK: {
		// New value shows at once, then: off 1 s, on 1 s, off 1 s, back on (stays on).
		bool on = last || elapsed_ms < 500.0f || (elapsed_ms >= 1500.0f && elapsed_ms < 2500.0f);
		if (on)
			draw_tex(ef, t.new_tex, t.nw, t.nh, oxn, oyn, 1.0f, cy, 1.0f);
		break;
	}
	case TR_HIGHLIGHT:
		gs_matrix_push();
		gs_matrix_translate3f(oxn, oyn, 0.0f);
		draw_solid(t.nw, t.nh, d->cfg.hl_color, 1.0f - p);
		gs_matrix_pop();
		draw_tex(ef, t.new_tex, t.nw, t.nh, oxn, oyn, 1.0f, cy, 1.0f);
		break;
	default:
		draw_tex(ef, t.new_tex, t.nw, t.nh, oxn, oyn, 1.0f, cy, 1.0f);
		break;
	}

	gs_blend_state_pop();
	gs_texrender_end(t.comp_tr);

	gs_texture_t *ct = gs_texrender_get_texture(t.comp_tr);
	gs_effect_t *def = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	if (ct && def) {
		gs_eparam_t *img = gs_effect_get_param_by_name(def, "image");
		gs_effect_set_texture(img, ct);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		while (gs_effect_loop(def, "Draw"))
			gs_draw_sprite(ct, 0, W, H);
		gs_blend_state_pop();
	}
	if (last)
		t.active = false;
	return true;
}

static const char *st_get_name(void *)
{
	return "Scoreboard / StatCrew Text";
}

static const char *si_get_name(void *)
{
	return "Scoreboard / StatCrew Image";
}

// UI thread: just hand the new settings over; the graphics thread applies them.
static void st_update(void *data, obs_data_t *s)
{
	auto *d = (st_data *)data;
	Cfg c;
	c.src = obs_data_get_string(s, "source");
	c.key = obs_data_get_string(s, "element");
	c.backup_key = obs_data_get_string(s, "backup_element");
	c.prefix = obs_data_get_string(s, "prefix");
	c.suffix = obs_data_get_string(s, "suffix");
	c.fallback = obs_data_get_string(s, "fallback");
	c.image_folder = obs_data_get_string(s, "image_folder");
	c.fallback_image = obs_data_get_string(s, "fallback_image");
	c.upper = obs_data_get_bool(s, "upper");
	c.trim_ws = obs_data_get_bool(s, "trim");
	c.transition = (int)obs_data_get_int(s, "transition");
	c.ms = (int)obs_data_get_int(s, "transition_ms");
	c.from_blank = (int)obs_data_get_int(s, "transition_blank");
	c.halign = (int)obs_data_get_int(s, "tr_halign");
	c.valign = (int)obs_data_get_int(s, "tr_valign");
	c.hl_color = (uint32_t)obs_data_get_int(s, "highlight_color");

	obs_data_t *is = nullptr;
	if (!d->is_image) {
		is = obs_data_create();
		obs_data_apply(is, s);
	}

	std::lock_guard<std::mutex> l(d->mx);
	d->cfg_next = c;
	d->cfg_dirty = true;
	if (d->next_inner_settings)
		obs_data_release(d->next_inner_settings);
	d->next_inner_settings = is;
}

static void *st_create(obs_data_t *settings, obs_source_t *source)
{
	auto *d = new st_data();
	d->self = source;
	d->is_image = !strcmp(obs_source_get_id(source), "scoreboard_image");
	if (d->is_image) {
		d->inner_id = "image_source";
		d->inner = obs_source_create_private(d->inner_id, "scoreboard_image_inner", nullptr);
	} else {
		d->inner_id = find_text_id();
		if (d->inner_id)
			d->inner = obs_source_create_private(d->inner_id, "scoreboard_text_inner", nullptr);
		else
			blog(LOG_ERROR, "[scoreboard-text] no text source type found (text_gdiplus / text_ft2)");
	}
	st_update(d, settings);
	return d;
}

static void st_destroy(void *data)
{
	auto *d = (st_data *)data;
	if (d->inner)
		obs_source_release(d->inner);
	if (d->inner_settings)
		obs_data_release(d->inner_settings);
	if (d->next_inner_settings)
		obs_data_release(d->next_inner_settings);

	obs_enter_graphics();
	if (d->tr.old_tr)
		gs_texrender_destroy(d->tr.old_tr);
	if (d->tr.new_tr)
		gs_texrender_destroy(d->tr.new_tr);
	if (d->tr.comp_tr)
		gs_texrender_destroy(d->tr.comp_tr);
	obs_leave_graphics();

	delete d;
}

static void common_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "source", "scoreboard");
	obs_data_set_default_bool(s, "trim", true);
	obs_data_set_default_string(s, "fallback", "");
	obs_data_set_default_int(s, "transition", TR_NONE);
	obs_data_set_default_int(s, "transition_ms", 400);
	obs_data_set_default_int(s, "transition_blank", -1);
	obs_data_set_default_int(s, "tr_halign", 1);
	obs_data_set_default_int(s, "tr_valign", 1);
	obs_data_set_default_int(s, "highlight_color", (long long)0xFF00FFFFLL);
}

static void st_defaults(obs_data_t *s)
{
	if (const char *id = find_text_id()) {
		obs_data_t *dd = obs_get_source_defaults(id);
		if (dd) {
			obs_data_apply(s, dd);
			obs_data_release(dd);
		}
	}
	common_defaults(s);
}

static void si_defaults(obs_data_t *s)
{
	common_defaults(s);
}

/* ---- properties ---- */

static void fill_list(obs_property_t *lp, const std::vector<Entry> &es, bool ok, const std::string &cur,
		      const std::string &filt, bool optional, const std::string &folder, const std::string &src)
{
	obs_property_list_clear(lp);
	bool have_cur = false;

	for (const auto &e : es) {
		bool is_cur = (e.key == cur);
		if (!filt.empty() && !is_cur && lower(e.label).find(filt) == std::string::npos)
			continue;
		std::string v = e.value;
		for (auto &c : v)
			if (c == '\n' || c == '\r')
				c = '|';
		if (v.size() > 24)
			v = v.substr(0, 24) + "...";
		std::string name = e.label + "   [" + v + "]";
		obs_property_list_add_string(lp, name.c_str(), e.key.c_str());
		if (is_cur)
			have_cur = true;
	}

	if (!cur.empty() && !have_cur) {
		std::string name = "(not in file) " + cur;
		obs_property_list_insert_string(lp, 0, name.c_str(), cur.c_str());
	}
	if (!ok) {
		const SrcDef *sd = find_src(src);
		std::string name = folder.empty()
					   ? std::string("(no data folder set - Tools > AGI Scoreboard Interface)")
					   : std::string("(can't read ") + (sd ? sd->file : "file") + " in the data folder)";
		obs_property_list_insert_string(lp, 0, name.c_str(), "");
	}
	if (optional)
		obs_property_list_insert_string(lp, 0, "(none)", "");
}

static void populate(obs_properties_t *props, obs_data_t *s)
{
	obs_property_t *lp = obs_properties_get(props, "element");
	obs_property_t *bp = obs_properties_get(props, "backup_element"); // image sources only
	if (!lp && !bp)
		return;

	std::string folder = get_folder();
	std::string src = obs_data_get_string(s, "source");
	std::string filt = lower(obs_data_get_string(s, "filter"));

	std::vector<Entry> es;
	bool ok = load_entries(folder, src, es);

	if (lp)
		fill_list(lp, es, ok, obs_data_get_string(s, "element"), filt, false, folder, src);
	if (bp)
		fill_list(bp, es, ok, obs_data_get_string(s, "backup_element"), filt, true, folder, src);
}

static bool on_changed(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	populate(props, s);
	return true;
}

static bool on_refresh_clicked(obs_properties_t *props, obs_property_t *, void *priv)
{
	auto *d = (st_data *)priv;
	obs_data_t *s = obs_source_get_settings(d->self);
	populate(props, s);
	obs_data_release(s);
	return true;
}

static obs_properties_t *st_properties(void *data)
{
	auto *d = (st_data *)data;
	obs_properties_t *p = obs_properties_create();

	std::string f = get_folder();
	std::string info = f.empty() ? "Data folder: NOT SET. Choose it in the OBS Tools menu > AGI Scoreboard Interface"
				     : "Data folder (change in Tools menu): " + f;
	obs_properties_add_text(p, "folderinfo", info.c_str(), OBS_TEXT_INFO);

	obs_property_t *ps = obs_properties_add_list(p, "source", "Source", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (const auto &s : kSources)
		obs_property_list_add_string(ps, s.label, s.id);
	obs_property_set_modified_callback(ps, on_changed);

	obs_property_t *pfl = obs_properties_add_text(p, "filter", "Filter Elements", OBS_TEXT_DEFAULT);
	obs_property_set_long_description(pfl, "Type part of a name (e.g. 'home in-game player 1') to shorten the Element list");
	obs_property_set_modified_callback(pfl, on_changed);

	obs_properties_add_list(p, "element", "Element", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_properties_add_button2(p, "refresh", "Reload Element List", on_refresh_clicked, d);

	if (d->is_image) {
		obs_property_t *pbk = obs_properties_add_list(p, "backup_element", "Backup Element (used if no image is found)", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_set_long_description(pbk, "If nothing matches the Element above, this element is tried the same way (e.g. a relay's team name is in the last-name field)");
		obs_property_t *pf = obs_properties_add_path(p, "image_folder", "Image Folder", OBS_PATH_DIRECTORY, nullptr, nullptr);
		obs_property_set_long_description(pf, "Looks for <value>.png (also jpg, jpeg, webp, gif, bmp, svg, tga). Example: hscore = 7 shows 7.png");
		obs_properties_add_path(p, "fallback_image", "Image If Not Found (optional)", OBS_PATH_FILE,
					"Images (*.png *.jpg *.jpeg *.webp *.gif *.bmp *.svg *.tga);;All Files (*.*)", nullptr);
		obs_properties_add_bool(p, "trim", "Trim Spaces Around Value");
	} else {
		obs_properties_add_text(p, "prefix", "Text Before", OBS_TEXT_DEFAULT);
		obs_properties_add_text(p, "suffix", "Text After", OBS_TEXT_DEFAULT);
		obs_properties_add_text(p, "fallback", "Text If Unavailable", OBS_TEXT_DEFAULT);
		obs_properties_add_bool(p, "trim", "Trim Spaces Around Value");
		obs_properties_add_bool(p, "upper", "Force Uppercase");
	}

	obs_property_t *pt = obs_properties_add_list(p, "transition", "Value Change Transition", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(pt, "None (instant)", TR_NONE);
	obs_property_list_add_int(pt, "Fade", TR_FADE);
	obs_property_list_add_int(pt, "Scroll (slot reel)", TR_SCROLL);
	obs_property_list_add_int(pt, "Flip", TR_FLIP);
	obs_property_list_add_int(pt, "Blink", TR_BLINK);
	obs_property_list_add_int(pt, "Highlight", TR_HIGHLIGHT);
	obs_property_t *pb = obs_properties_add_list(p, "transition_blank", "Transition When Blank Becomes Text", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_set_long_description(pb, "Used instead of the transition above when the previous value was empty and now has content (for example when results page in)");
	obs_property_list_add_int(pb, "Same as above", -1);
	obs_property_list_add_int(pb, "None (instant)", TR_NONE);
	obs_property_list_add_int(pb, "Fade", TR_FADE);
	obs_property_list_add_int(pb, "Scroll (slot reel)", TR_SCROLL);
	obs_property_list_add_int(pb, "Flip", TR_FLIP);
	obs_property_list_add_int(pb, "Blink", TR_BLINK);
	obs_property_list_add_int(pb, "Highlight", TR_HIGHLIGHT);
	obs_property_t *pd = obs_properties_add_int_slider(p, "transition_ms", "Transition Duration (ms)", 50, 3000, 10);
	obs_property_set_long_description(pd, "Not used by Blink, which always runs: value shows, off 1 s, on 1 s, off 1 s, on");
	obs_property_t *ph = obs_properties_add_list(p, "tr_halign", "Transition Horizontal Alignment", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_set_long_description(ph, "Where old/new content of different widths sits during a transition. Match your item: Center for a centered bounding box, Left if the item is anchored to its left edge.");
	obs_property_list_add_int(ph, "Left", 0);
	obs_property_list_add_int(ph, "Center", 1);
	obs_property_list_add_int(ph, "Right", 2);
	obs_property_t *pv = obs_properties_add_list(p, "tr_valign", "Transition Vertical Alignment", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(pv, "Top", 0);
	obs_property_list_add_int(pv, "Middle", 1);
	obs_property_list_add_int(pv, "Bottom", 2);
	obs_properties_add_color_alpha(p, "highlight_color", "Highlight Color");

	if (!d->is_image && d->inner) {
		obs_properties_t *ip = obs_source_properties(d->inner);
		if (ip) {
			static const char *drop[] = {"text", "text_file", "from_file", "read_from_file", "file"};
			for (const char *n : drop)
				obs_properties_remove_by_name(ip, n);
			obs_properties_add_group(p, "appearance", "Text Appearance", OBS_GROUP_NORMAL, ip);
		}
	}

	obs_data_t *s = obs_source_get_settings(d->self);
	populate(p, s);
	obs_data_release(s);
	return p;
}

/* ---- runtime ---- */

// Runs every video frame, so changes show up within one frame.
static void st_tick(void *data, float)
{
	auto *d = (st_data *)data;
	bool force = false;
	{
		std::lock_guard<std::mutex> l(d->mx);
		if (d->cfg_dirty) {
			d->cfg = d->cfg_next;
			d->cfg_dirty = false;
			force = true;
			if (d->next_inner_settings) {
				if (d->inner_settings)
					obs_data_release(d->inner_settings);
				d->inner_settings = d->next_inner_settings;
				d->next_inner_settings = nullptr;
			}
		}
	}
	if (force)
		d->seen_idx = -1;

	// Create the transition effect/textures ahead of the first use (avoids a hitch).
	if (!d->warmed && (d->cfg.transition != TR_NONE || d->cfg.from_blank > 0)) {
		d->warmed = true;
		obs_enter_graphics();
		get_mult_effect();
		if (!d->tr.comp_tr)
			d->tr.comp_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (!d->tr.old_tr)
			d->tr.old_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (!d->tr.new_tr)
			d->tr.new_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		obs_leave_graphics();
	}

	refresh(d, force);

	// Begin the transition here, before the scene asks for our size this frame,
	// so the very first animated frame is already laid out for the larger canvas.
	if (d->pending) {
		obs_enter_graphics();
		begin_swap(d);
		obs_leave_graphics();
	}
}

static void st_render(void *data, gs_effect_t *)
{
	auto *d = (st_data *)data;
	if (!d->inner)
		return;
	if (d->tr.active && render_transition(d))
		return;
	obs_source_video_render(d->inner);
}

static uint32_t st_width(void *data)
{
	auto *d = (st_data *)data;
	if (!d->inner)
		return 0;
	uint32_t w = obs_source_get_width(d->inner);
	return d->tr.active ? std::max(w, std::max(d->tr.ow, d->tr.nw)) : w;
}

static uint32_t st_height(void *data)
{
	auto *d = (st_data *)data;
	if (!d->inner)
		return 0;
	uint32_t h = obs_source_get_height(d->inner);
	return d->tr.active ? std::max(h, std::max(d->tr.oh, d->tr.nh)) : h;
}

static void st_show(void *data)
{
	auto *d = (st_data *)data;
	if (d->inner)
		obs_source_inc_showing(d->inner);
}

static void st_hide(void *data)
{
	auto *d = (st_data *)data;
	if (d->inner)
		obs_source_dec_showing(d->inner);
}

static void st_activate(void *data)
{
	auto *d = (st_data *)data;
	if (d->inner)
		obs_source_inc_active(d->inner);
}

static void st_deactivate(void *data)
{
	auto *d = (st_data *)data;
	if (d->inner)
		obs_source_dec_active(d->inner);
}

static obs_source_info st_info = {};
static obs_source_info si_info = {};

static void fill_common(obs_source_info &i)
{
	i.type = OBS_SOURCE_TYPE_INPUT;
	i.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	i.create = st_create;
	i.destroy = st_destroy;
	i.update = st_update;
	i.get_properties = st_properties;
	i.video_tick = st_tick;
	i.video_render = st_render;
	i.get_width = st_width;
	i.get_height = st_height;
	i.show = st_show;
	i.hide = st_hide;
	i.activate = st_activate;
	i.deactivate = st_deactivate;
}

bool obs_module_load(void)
{
	load_config();
	g_stop = false;
	g_worker = std::thread(worker_main);

	fill_common(st_info);
	st_info.id = "scoreboard_text";
	st_info.icon_type = OBS_ICON_TYPE_TEXT;
	st_info.get_name = st_get_name;
	st_info.get_defaults = st_defaults;
	obs_register_source(&st_info);

	fill_common(si_info);
	si_info.id = "scoreboard_image";
	si_info.icon_type = OBS_ICON_TYPE_IMAGE;
	si_info.get_name = si_get_name;
	si_info.get_defaults = si_defaults;
	obs_register_source(&si_info);

	obs_frontend_add_tools_menu_item("AGI Scoreboard Interface", open_settings_cb, nullptr);
	return true;
}

void obs_module_unload(void)
{
	g_stop = true;
	if (g_worker.joinable())
		g_worker.join();

	if (g_mult_effect) {
		obs_enter_graphics();
		gs_effect_destroy(g_mult_effect);
		obs_leave_graphics();
		g_mult_effect = nullptr;
	}
}

const char *obs_module_description(void)
{
	return "Text and image sources driven by scoreboard.json, StatCrew XML, FinishLynx and football stats files";
}
