#include "studio_project.h"
#include "paths.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace
{
namespace fs = std::filesystem;

std::int64_t now_unix_sec()
{
    return (std::int64_t)std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

// ---------------------------------------------------------------------
// UTF-8
// ---------------------------------------------------------------------
std::uint32_t utf8_next(const std::string &s, std::size_t &i)
{
    if (i >= s.size())
        return 0;
    const unsigned char c = (unsigned char)s[i++];
    if (c < 0x80)
        return c;
    int extra = 0;
    std::uint32_t cp = 0;
    if ((c & 0xE0) == 0xC0)
    {
        extra = 1;
        cp = c & 0x1F;
    }
    else if ((c & 0xF0) == 0xE0)
    {
        extra = 2;
        cp = c & 0x0F;
    }
    else if ((c & 0xF8) == 0xF0)
    {
        extra = 3;
        cp = c & 0x07;
    }
    else
        return c;
    for (int k = 0; k < extra && i < s.size(); ++k)
    {
        const unsigned char n = (unsigned char)s[i];
        if ((n & 0xC0) != 0x80)
            break;
        cp = (cp << 6) | (n & 0x3F);
        ++i;
    }
    return cp;
}

void utf8_append(std::string &out, std::uint32_t cp)
{
    if (cp <= 0x7F)
    {
        out.push_back((char)cp);
    }
    else if (cp <= 0x7FF)
    {
        out.push_back((char)(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
    else if (cp <= 0xFFFF)
    {
        out.push_back((char)(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
    else
    {
        out.push_back((char)(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

std::string trim_ascii(const std::string &s)
{
    std::size_t a = 0, b = s.size();
    while (a < b && ((unsigned char)s[a] <= ' '))
        ++a;
    while (b > a && ((unsigned char)s[b - 1] <= ' '))
        --b;
    return s.substr(a, b - a);
}

std::string lower_ascii(std::string s)
{
    for (char &c : s)
    {
        const unsigned char uc = (unsigned char)c;
        if (uc >= 'A' && uc <= 'Z')
            c = (char)(uc + ('a' - 'A'));
        else if (uc < 0x80)
            c = (char)std::tolower(uc);
    }
    return s;
}

std::string normalize_match_text(const std::string &s)
{
    std::string out;
    bool space = false;
    for (unsigned char c : s)
    {
        if (c <= ' ')
        {
            space = true;
            continue;
        }
        if (space && !out.empty())
            out.push_back(' ');
        space = false;
        if (c >= 'A' && c <= 'Z')
            out.push_back((char)(c + ('a' - 'A')));
        else
            out.push_back((char)c);
    }
    return out;
}

// ---------------------------------------------------------------------
// Minimal JSON value/parser/writer for the .studio.json schema.
// ---------------------------------------------------------------------
struct JVal
{
    enum Type
    {
        Null,
        Bool,
        Num,
        Str,
        Arr,
        Obj
    } type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JVal> arr;
    std::map<std::string, JVal> obj;

    const JVal *get(const char *key) const
    {
        if (type != Obj)
            return nullptr;
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
    std::string str(const char *key, const std::string &def = std::string()) const
    {
        const JVal *v = get(key);
        return v && v->type == Str ? v->s : def;
    }
    double num(const char *key, double def = 0.0) const
    {
        const JVal *v = get(key);
        return v && v->type == Num ? v->n : def;
    }
    std::int64_t i64(const char *key, std::int64_t def = 0) const
    {
        const JVal *v = get(key);
        return v && v->type == Num ? (std::int64_t)v->n : def;
    }
    bool boolean(const char *key, bool def = false) const
    {
        const JVal *v = get(key);
        return v && v->type == Bool ? v->b : def;
    }
    const std::vector<JVal> &items() const
    {
        static const std::vector<JVal> empty;
        return type == Arr ? arr : empty;
    }
};

struct JsonParser
{
    const std::string &text;
    std::size_t pos = 0;
    bool ok = true;

    explicit JsonParser(const std::string &t) : text(t) {}
    void ws()
    {
        while (pos < text.size() &&
               (text[pos] == ' ' || text[pos] == '\n' || text[pos] == '\r' ||
                text[pos] == '\t'))
            ++pos;
    }
    bool consume(char c)
    {
        ws();
        if (pos < text.size() && text[pos] == c)
        {
            ++pos;
            return true;
        }
        return false;
    }
    std::string parse_string()
    {
        std::string out;
        ws();
        if (pos >= text.size() || text[pos] != '"')
        {
            ok = false;
            return out;
        }
        ++pos;
        while (pos < text.size())
        {
            const char c = text[pos++];
            if (c == '"')
                return out;
            if (c == '\\')
            {
                if (pos >= text.size())
                    break;
                const char e = text[pos++];
                switch (e)
                {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                {
                    auto hex = [&](int &v) -> bool {
                        v = 0;
                        for (int k = 0; k < 4; ++k)
                        {
                            if (pos >= text.size())
                                return false;
                            const char h = text[pos++];
                            int d = -1;
                            if (h >= '0' && h <= '9')
                                d = h - '0';
                            else if (h >= 'a' && h <= 'f')
                                d = 10 + h - 'a';
                            else if (h >= 'A' && h <= 'F')
                                d = 10 + h - 'A';
                            if (d < 0)
                                return false;
                            v = (v << 4) | d;
                        }
                        return true;
                    };
                    int hi = 0;
                    if (hex(hi))
                        utf8_append(out, (std::uint32_t)hi);
                }
                break;
                default: out.push_back(e); break;
                }
            }
            else
                out.push_back(c);
        }
        ok = false;
        return out;
    }
    JVal parse_number()
    {
        ws();
        const std::size_t start = pos;
        if (pos < text.size() && (text[pos] == '-' || text[pos] == '+'))
            ++pos;
        while (pos < text.size() &&
               ((text[pos] >= '0' && text[pos] <= '9') || text[pos] == '.' ||
                text[pos] == 'e' || text[pos] == 'E' || text[pos] == '+' ||
                text[pos] == '-'))
            ++pos;
        JVal v;
        v.type = JVal::Num;
        const std::string num = text.substr(start, pos - start);
        v.n = num.empty() ? 0.0 : std::atof(num.c_str());
        return v;
    }
    JVal parse_value(int depth = 0)
    {
        JVal v;
        if (depth > 32)
        {
            ok = false;
            return v;
        }
        ws();
        if (pos >= text.size())
        {
            ok = false;
            return v;
        }
        const char c = text[pos];
        if (c == '"')
        {
            v.type = JVal::Str;
            v.s = parse_string();
            return v;
        }
        if (c == '{')
        {
            ++pos;
            v.type = JVal::Obj;
            ws();
            if (consume('}'))
                return v;
            while (ok)
            {
                ws();
                const std::string key = parse_string();
                if (!consume(':'))
                {
                    ok = false;
                    break;
                }
                v.obj[key] = parse_value(depth + 1);
                ws();
                if (consume('}'))
                    break;
                if (!consume(','))
                {
                    ok = false;
                    break;
                }
            }
            return v;
        }
        if (c == '[')
        {
            ++pos;
            v.type = JVal::Arr;
            ws();
            if (consume(']'))
                return v;
            while (ok)
            {
                v.arr.push_back(parse_value(depth + 1));
                ws();
                if (consume(']'))
                    break;
                if (!consume(','))
                {
                    ok = false;
                    break;
                }
            }
            return v;
        }
        if (c == 't' && text.compare(pos, 4, "true") == 0)
        {
            pos += 4;
            v.type = JVal::Bool;
            v.b = true;
            return v;
        }
        if (c == 'f' && text.compare(pos, 5, "false") == 0)
        {
            pos += 5;
            v.type = JVal::Bool;
            return v;
        }
        if (c == 'n' && text.compare(pos, 4, "null") == 0)
        {
            pos += 4;
            return v;
        }
        if (c == '-' || (c >= '0' && c <= '9'))
            return parse_number();
        ok = false;
        return v;
    }
    bool parse(JVal &out)
    {
        out = parse_value();
        ws();
        return ok && pos == text.size();
    }
};

std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                out += buf;
            }
            else
                out.push_back((char)c);
            break;
        }
    }
    return out;
}

std::string jstr(const std::string &s)
{
    return "\"" + json_escape(s) + "\"";
}

std::string jnum(double v)
{
    if (!std::isfinite(v))
        v = 0.0;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", v);
    return buf;
}

std::string jint(std::int64_t v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%lld", (long long)v);
    return buf;
}

bool parse_json_file(const std::string &path, JVal &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.good())
        return false;
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    if (text.empty())
        return false;
    JsonParser p(text);
    return p.parse(out);
}

bool atomic_write_text(const std::string &path, const std::string &text)
{
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.good())
        return false;
    out.write(text.data(), (std::streamsize)text.size());
    out.flush();
    if (!out.good())
    {
        out.close();
        std::remove(tmp.c_str());
        return false;
    }
    out.close();
    fs::remove(path, ec);
    fs::rename(tmp, path, ec);
    if (ec)
    {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------
// Project JSON
// ---------------------------------------------------------------------
std::string serialize_project(const SongProject &p)
{
    std::string o;
    o.reserve(4096);
    o += "{";
    o += "\"schema_version\":" + jint(p.schema_version > 0 ? p.schema_version : 2);
    o += ",\"project_id\":" + jstr(p.id);
    o += ",\"title\":" + jstr(p.title);
    o += ",\"artist\":" + jstr(p.artist);
    o += ",\"created_at\":" + jint(p.created_at);
    o += ",\"updated_at\":" + jint(p.updated_at);
    o += ",\"last_opened_at\":" + jint(p.last_opened_at);
    o += ",\"beat_source\":" + jstr(p.beat_source);
    o += ",\"audio_path\":" + jstr(p.audio_path);
    o += ",\"yt_video_id\":" + jstr(p.yt_video_id);
    o += ",\"beat_title\":" + jstr(p.beat_title);
    o += ",\"beat_artist\":" + jstr(p.beat_artist);
    o += ",\"thumbnail_path\":" + jstr(p.thumbnail);
    o += ",\"duration_sec\":" + jnum(p.duration_sec);
    o += ",\"bpm\":" + jnum(p.bpm);
    o += ",\"bpm_multiplier\":" + jnum(p.bpm_multiplier);
    o += ",\"snap_mode\":" + jstr(p.snap_mode);
    o += ",\"pre_roll_mode\":" + jint(p.pre_roll_mode);
    o += ",\"reaction_offset_ms\":" + jint(p.reaction_offset_ms);
    o += ",\"loop_enabled\":" + std::string(p.loop_enabled ? "true" : "false");
    o += ",\"loop_a\":" + jnum(p.loop_a);
    o += ",\"loop_b\":" + jnum(p.loop_b);
    o += ",\"scratchpad\":" + jstr(p.scratchpad);
    o += ",\"zoom\":" + jnum(p.zoom);
    o += ",\"following\":" + std::string(p.following ? "true" : "false");
    o += ",\"snap\":" + std::string(p.snap ? "true" : "false");
    o += ",\"beat_id\":" + jstr(p.beat.id);
    o += ",\"beat_url\":" + jstr(p.beat.url);
    o += ",\"sections\":[";
    for (std::size_t i = 0; i < p.cues.size(); ++i)
    {
        const Cue &c = p.cues[i];
        if (i)
            o += ",";
        o += "{\"id\":" + jstr(c.id);
        o += ",\"name\":" + jstr(c.label);
        o += ",\"type\":" + jstr(c.section_type);
        o += ",\"color_idx\":" + jint(c.color);
        o += ",\"start_sec\":" + jnum(c.time);
        o += ",\"cue_type\":" + jint(c.type);
        o += ",\"lyric_id\":" + jstr(c.lyric_id) + "}";
    }
    o += "],\"lines\":[";
    for (std::size_t i = 0; i < p.lyrics.size(); ++i)
    {
        const LyricLine &l = p.lyrics[i];
        if (i)
            o += ",";
        o += "{\"id\":" + jstr(l.id);
        o += ",\"text\":" + jstr(l.text);
        if (l.start_sec >= 0.0)
            o += ",\"start_sec\":" + jnum(l.start_sec);
        if (l.end_sec >= 0.0)
            o += ",\"end_sec\":" + jnum(l.end_sec);
        if (!l.section_id.empty())
            o += ",\"section_id\":" + jstr(l.section_id);
        if (!l.cue_id.empty())
            o += ",\"cue_id\":" + jstr(l.cue_id);
        o += "}";
    }
    o += "]}\n";
    return o;
}

bool deserialize_project(const JVal &root, SongProject &out)
{
    if (root.type != JVal::Obj)
        return false;
    SongProject p;
    p.schema_version = (int)root.num("schema_version", 2.0);
    if (p.schema_version <= 0)
        p.schema_version = 2;
    p.id = root.str("project_id");
    if (p.id.empty())
        p.id = root.str("id");
    p.title = root.str("title");
    p.artist = root.str("artist");
    p.created_at = root.i64("created_at");
    p.updated_at = root.i64("updated_at");
    p.last_opened_at = root.i64("last_opened_at");
    p.beat_source = root.str("beat_source");
    p.audio_path = root.str("audio_path");
    p.yt_video_id = root.str("yt_video_id");
    p.beat_title = root.str("beat_title");
    p.beat_artist = root.str("beat_artist");
    p.thumbnail = root.str("thumbnail_path", root.str("thumbnail"));
    p.duration_sec = root.num("duration_sec");
    p.bpm = root.num("bpm");
    p.bpm_multiplier = root.num("bpm_multiplier", 1.0);
    p.snap_mode = root.str("snap_mode", "bar");
    p.pre_roll_mode = (int)root.i64("pre_roll_mode");
    p.reaction_offset_ms = (int)root.i64("reaction_offset_ms");
    p.loop_enabled = root.boolean("loop_enabled");
    p.loop_a = root.num("loop_a", -1.0);
    p.loop_b = root.num("loop_b", -1.0);
    p.scratchpad = root.str("scratchpad");
    p.zoom = (float)root.num("zoom", 90.0);
    p.following = root.boolean("following", true);
    p.snap = root.boolean("snap", p.snap_mode != "off");

    p.beat.id = root.str("beat_id");
    p.beat.title = p.beat_title;
    p.beat.artist = p.beat_artist;
    p.beat.thumbnail_url = p.thumbnail;
    p.beat.url = root.str("beat_url");
    p.beat.duration_sec = (int)std::lround(p.duration_sec);
    if (p.beat_source == "local")
    {
        if (!p.audio_path.empty())
            p.beat.url = p.audio_path;
        if (p.beat.id.empty())
            p.beat.id = p.audio_path;
    }
    else if (p.beat_source == "ytmusic")
    {
        if (p.beat.id.empty())
            p.beat.id = p.yt_video_id;
    }

    const JVal *secs = root.get("sections");
    if (secs && secs->type == JVal::Arr)
    {
        for (const JVal &sv : secs->items())
        {
            if (sv.type != JVal::Obj)
                continue;
            Cue c;
            c.id = sv.str("id");
            c.label = sv.str("name", sv.str("label"));
            c.section_type = sv.str("type", "Section");
            c.color = (int)sv.i64("color_idx", sv.i64("color"));
            c.time = sv.num("start_sec", sv.num("time"));
            c.type = (int)sv.i64("cue_type", 1);
            c.lyric_id = sv.str("lyric_id");
            if (!c.id.empty())
                p.cues.push_back(std::move(c));
        }
    }
    const JVal *lines = root.get("lines");
    if (lines && lines->type == JVal::Arr)
    {
        for (const JVal &lv : lines->items())
        {
            if (lv.type != JVal::Obj)
                continue;
            LyricLine l;
            l.id = lv.str("id");
            l.text = lv.str("text");
            l.start_sec = lv.get("start_sec") ? lv.num("start_sec", -1.0) : -1.0;
            l.end_sec = lv.get("end_sec") ? lv.num("end_sec", -1.0) : -1.0;
            l.section_id = lv.str("section_id");
            l.cue_id = lv.str("cue_id");
            if (l.section_id.empty())
                l.section_id = l.cue_id;
            if (l.cue_id.empty())
                l.cue_id = l.section_id;
            if (!l.id.empty() || !l.text.empty())
                p.lyrics.push_back(std::move(l));
        }
    }
    out = std::move(p);
    return true;
}

bool parse_project_text(const std::string &text, SongProject &out)
{
    if (text.empty())
        return false;
    JVal root;
    JsonParser parser(text);
    if (!parser.parse(root) || root.type != JVal::Obj)
        return false;
    return deserialize_project(root, out);
}

// Legacy tab-separated .cfproj loader (kept private for non-destructive
// one-time migration; old files are never modified or deleted).
std::vector<std::string> split_tabs(const std::string &line)
{
    std::vector<std::string> out;
    std::size_t start = 0;
    for (;;)
    {
        const std::size_t p = line.find('\t', start);
        if (p == std::string::npos)
        {
            out.push_back(line.substr(start));
            break;
        }
        out.push_back(line.substr(start, p - start));
        start = p + 1;
    }
    return out;
}

std::string unesc_legacy(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '\\' && i + 1 < s.size())
        {
            const char n = s[++i];
            if (n == 't')
                out += '\t';
            else if (n == 'n')
                out += '\n';
            else if (n == 'r')
                out += '\r';
            else
                out += n;
        }
        else
            out += s[i];
    }
    return out;
}

bool load_legacy_cfproj(const std::string &path, SongProject &out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.good())
        return false;
    SongProject p;
    std::string line;
    if (!std::getline(in, line))
        return false;
    if (line.rfind("CFPROJECT", 0) != 0)
        return false;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        const std::vector<std::string> f = split_tabs(line);
        const std::string &key = f[0];
        auto get = [&](std::size_t i) {
            return i < f.size() ? unesc_legacy(f[i]) : std::string();
        };
        if (key == "id")
            p.id = get(1);
        else if (key == "title")
            p.title = get(1);
        else if (key == "beat_id")
            p.beat.id = get(1);
        else if (key == "beat_title")
            p.beat.title = get(1);
        else if (key == "beat_artist")
            p.beat.artist = get(1);
        else if (key == "beat_thumb")
            p.beat.thumbnail_url = get(1);
        else if (key == "beat_url")
            p.beat.url = get(1);
        else if (key == "beat_duration")
            p.beat.duration_sec = std::atoi(get(1).c_str());
        else if (key == "zoom")
            p.zoom = (float)std::atof(get(1).c_str());
        else if (key == "follow")
            p.following = get(1) != "0";
        else if (key == "snap")
            p.snap = get(1) != "0";
        else if (key == "loop_a")
            p.loop_a = std::atof(get(1).c_str());
        else if (key == "loop_b")
            p.loop_b = std::atof(get(1).c_str());
        else if (key == "loop_enabled")
            p.loop_enabled = get(1) != "0";
        else if (key == "lyric")
        {
            LyricLine l;
            l.id = get(1);
            l.cue_id = get(2);
            l.section_id = l.cue_id;
            l.text = get(3);
            if (!l.id.empty())
                p.lyrics.push_back(std::move(l));
        }
        else if (key == "cue")
        {
            Cue c;
            c.id = get(1);
            c.time = std::atof(get(2).c_str());
            c.type = std::atoi(get(3).c_str());
            c.color = std::atoi(get(4).c_str());
            c.label = get(5);
            c.lyric_id = get(6);
            c.section_type = c.type == 1 ? "Section" : (c.type == 2 ? "Note" : "Marker");
            if (!c.id.empty())
                p.cues.push_back(std::move(c));
        }
    }
    if (p.id.empty())
        p.id = fs::path(path).stem().string();
    for (LyricLine &l : p.lyrics)
    {
        if (l.start_sec < 0.0)
        {
            for (const Cue &c : p.cues)
                if (!l.cue_id.empty() && c.id == l.cue_id)
                {
                    l.start_sec = c.time;
                    break;
                }
        }
    }
    p.beat_title = p.beat.title;
    p.beat_artist = p.beat.artist;
    p.thumbnail = p.beat.thumbnail_url;
    p.duration_sec = (double)p.beat.duration_sec;
    if (!p.beat.url.empty() &&
        (p.beat.id.empty() || p.beat.id.rfind("local:", 0) == 0 ||
         p.beat.url.rfind("/", 0) == 0 || p.beat.url.find(":\\") != std::string::npos))
    {
        p.beat_source = "local";
        p.audio_path = p.beat.url;
    }
    else if (!p.beat.id.empty())
        p.beat_source = "ytmusic";
    else
        p.beat_source = "none";
    p.snap_mode = p.snap ? "bar" : "off";
    std::error_code ec;
    const auto ft = fs::last_write_time(path, ec);
    if (!ec)
    {
        const auto s = std::chrono::duration_cast<std::chrono::seconds>(
            ft.time_since_epoch());
        p.updated_at = (std::int64_t)s.count();
        p.created_at = p.updated_at;
    }
    out = std::move(p);
    return true;
}

// ---------------------------------------------------------------------
// Index persistence
// ---------------------------------------------------------------------
std::string serialize_summary(const StudioProjectSummary &s)
{
    std::string o = "{";
    o += "\"project_id\":" + jstr(s.id);
    o += ",\"title\":" + jstr(s.title);
    o += ",\"artist\":" + jstr(s.artist);
    o += ",\"beat_source\":" + jstr(s.beat_source);
    o += ",\"audio_path\":" + jstr(s.audio_path);
    o += ",\"yt_video_id\":" + jstr(s.yt_video_id);
    o += ",\"beat_title\":" + jstr(s.beat_title);
    o += ",\"beat_artist\":" + jstr(s.beat_artist);
    o += ",\"thumbnail_path\":" + jstr(s.thumbnail);
    o += ",\"duration_sec\":" + jnum(s.duration_sec);
    o += ",\"bpm\":" + jnum(s.bpm);
    o += ",\"bpm_multiplier\":" + jnum(s.bpm_multiplier);
    o += ",\"total_lines\":" + jint(s.total_lines);
    o += ",\"timed_lines\":" + jint(s.timed_lines);
    o += ",\"section_count\":" + jint(s.section_count);
    o += ",\"beatless\":" + std::string(s.beatless ? "true" : "false");
    o += ",\"missing_beat\":" + std::string(s.missing_beat ? "true" : "false");
    o += ",\"created_at\":" + jint(s.created_at);
    o += ",\"updated_at\":" + jint(s.updated_at);
    o += ",\"last_opened_at\":" + jint(s.last_opened_at);
    o += "}";
    return o;
}

bool parse_summary(const JVal &v, StudioProjectSummary &out)
{
    if (v.type != JVal::Obj)
        return false;
    out.id = v.str("project_id");
    if (out.id.empty())
        return false;
    out.title = v.str("title");
    out.artist = v.str("artist");
    out.beat_source = v.str("beat_source", "none");
    out.audio_path = v.str("audio_path");
    out.yt_video_id = v.str("yt_video_id");
    out.beat_title = v.str("beat_title");
    out.beat_artist = v.str("beat_artist");
    out.thumbnail = v.str("thumbnail_path");
    out.duration_sec = v.num("duration_sec");
    out.bpm = v.num("bpm");
    out.bpm_multiplier = v.num("bpm_multiplier", 1.0);
    out.total_lines = (int)v.i64("total_lines");
    out.timed_lines = (int)v.i64("timed_lines");
    out.section_count = (int)v.i64("section_count");
    out.beatless = v.boolean("beatless", true);
    out.missing_beat = v.boolean("missing_beat");
    out.created_at = v.i64("created_at");
    out.updated_at = v.i64("updated_at");
    out.last_opened_at = v.i64("last_opened_at");
    return true;
}

std::vector<StudioProjectSummary> scan_project_summaries()
{
    std::vector<StudioProjectSummary> out;
    std::error_code ec;
    const fs::path dir = studio_projects_dir();
    if (!fs::is_directory(dir, ec))
        return out;
    for (const auto &entry : fs::directory_iterator(dir, ec))
    {
        if (ec)
            break;
        if (!entry.is_regular_file(ec))
            continue;
        const fs::path &path = entry.path();
        if (path.extension() != ".json")
            continue;
        const std::string name = path.filename().string();
        if (name == "index.json" || name.size() < 12 ||
            name.compare(name.size() - 12, 13, ".studio.json") != 0)
            continue;
        const std::string id = name.substr(0, name.size() - 12);
        SongProject p;
        if (!load_song_project(id, p))
            continue;
        out.push_back(summarize_project(p));
    }
    return out;
}

bool write_index(const std::vector<StudioProjectSummary> &items)
{
    std::string json = "{\"version\":1,\"projects\":[";
    for (std::size_t i = 0; i < items.size(); ++i)
    {
        if (i)
            json += ",";
        json += serialize_summary(items[i]);
    }
    json += "]}\n";
    return atomic_write_text(studio_project_index_path(), json);
}

bool sort_summaries(std::vector<StudioProjectSummary> &items,
                    const std::string &sort_mode)
{
    if (sort_mode == "name")
    {
        std::stable_sort(items.begin(), items.end(),
                         [](const auto &a, const auto &b) {
                             return lower_ascii(a.title) < lower_ascii(b.title);
                         });
        return true;
    }
    if (sort_mode == "bpm")
    {
        std::stable_sort(items.begin(), items.end(),
                         [](const auto &a, const auto &b) {
                             const double ba =
                                 studio_effective_bpm(a.bpm, a.bpm_multiplier);
                             const double bb =
                                 studio_effective_bpm(b.bpm, b.bpm_multiplier);
                             if (std::fabs(ba - bb) > 1e-6)
                                 return ba > bb;
                             return a.updated_at > b.updated_at;
                         });
        return true;
    }
    if (sort_mode == "modified")
    {
        std::stable_sort(items.begin(), items.end(),
                         [](const auto &a, const auto &b) {
                             return a.updated_at > b.updated_at;
                         });
        return true;
    }
    // recent
    std::stable_sort(items.begin(), items.end(),
                     [](const auto &a, const auto &b) {
                         const std::int64_t ra =
                             std::max(a.last_opened_at, a.updated_at);
                         const std::int64_t rb =
                             std::max(b.last_opened_at, b.updated_at);
                         return ra > rb;
                     });
    return true;
}

bool query_matches_project(const SongProject &p, const std::string &needle)
{
    if (needle.empty())
        return true;
    auto has = [&](const std::string &s) {
        return lower_ascii(s).find(needle) != std::string::npos;
    };
    if (has(p.title) || has(p.artist) || has(p.beat_title) ||
        has(p.beat_artist) || has(p.scratchpad))
        return true;
    for (const LyricLine &l : p.lyrics)
        if (has(l.text))
            return true;
    for (const Cue &c : p.cues)
        if (has(c.label) || has(c.section_type))
            return true;
    return false;
}

} // namespace

// =====================================================================
// Public API
// =====================================================================

std::string studio_projects_dir()
{
    return p100_config_path("studio/projects");
}

std::string studio_project_path(const std::string &project_id)
{
    return studio_projects_dir() + "/" + project_id + ".studio.json";
}

std::string studio_project_index_path()
{
    return studio_projects_dir() + "/index.json";
}

std::string studio_legacy_marker_path()
{
    return studio_projects_dir() + "/.legacy_migrated";
}

std::string studio_project_id_for_beat(const std::string &beat_id)
{
    std::string key;
    key.reserve(beat_id.size());
    for (unsigned char c : beat_id)
        key += (std::isalnum(c) || c == '_' || c == '-') ? (char)c : '_';
    if (key.empty())
        key = "untitled";
    return "beat_" + key;
}

std::string studio_project_id_from_title(const std::string &title,
                                         const std::string &beat_key)
{
    std::string base = "project";
    if (!beat_key.empty())
        base = studio_project_id_for_beat(beat_key);
    else
    {
        std::string slug;
        for (unsigned char c : title)
        {
            if (std::isalnum(c))
                slug.push_back((char)std::tolower(c));
            else if (!slug.empty() && slug.back() != '_')
                slug.push_back('_');
        }
        while (!slug.empty() && slug.back() == '_')
            slug.pop_back();
        if (!slug.empty())
            base = slug;
    }
    static std::atomic<unsigned> counter{0};
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s_%llx%u", base.c_str(),
                  (unsigned long long)us, counter.fetch_add(1));
    return buf;
}

std::string new_project_id(const std::string &beat_key)
{
    return studio_project_id_from_title("project", beat_key);
}

std::string new_studio_id(const char *prefix)
{
    static std::atomic<unsigned> counter{0};
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    char buf[80];
    std::snprintf(buf, sizeof(buf), "%s%llx%u", prefix ? prefix : "id",
                  (unsigned long long)us, counter.fetch_add(1));
    return buf;
}

std::string project_effective_beat_source(const SongProject &project)
{
    if (project.beat_source == "local" || project.beat_source == "ytmusic" ||
        project.beat_source == "none")
        return project.beat_source;
    if (!project.audio_path.empty() || !project.beat.url.empty())
        return "local";
    if (!project.yt_video_id.empty())
        return "ytmusic";
    return "none";
}

bool project_has_beat(const SongProject &project)
{
    const std::string src = project_effective_beat_source(project);
    if (src == "local")
        return !project.audio_path.empty() || !project.beat.url.empty();
    if (src == "ytmusic")
        return !project.yt_video_id.empty() || !project.beat.id.empty();
    return false;
}

bool project_beat_missing(const SongProject &project)
{
    const std::string src = project_effective_beat_source(project);
    if (src != "local")
        return false;
    std::string path = project.audio_path;
    if (path.empty())
        path = project.beat.url;
    if (path.empty())
        return true;
    std::error_code ec;
    return !fs::is_regular_file(path, ec);
}

std::string project_beat_label(const SongProject &project)
{
    const std::string src = project_effective_beat_source(project);
    if (src == "none" || !project_has_beat(project))
        return "Lyrics only";
    if (project_beat_missing(project))
        return "Missing beat";
    if (!project.beat_title.empty())
        return project.beat_title;
    if (!project.beat.title.empty())
        return project.beat.title;
    if (!project.audio_path.empty())
        return fs::path(project.audio_path).filename().string();
    if (!project.yt_video_id.empty())
        return project.yt_video_id;
    return "Beat";
}

void project_touch_updated(SongProject &project)
{
    const std::int64_t now = now_unix_sec();
    if (project.created_at <= 0)
        project.created_at = now;
    project.updated_at = now;
}

void project_mark_opened(SongProject &project)
{
    const std::int64_t now = now_unix_sec();
    if (project.created_at <= 0)
        project.created_at = now;
    project.last_opened_at = now;
}

void project_normalize(SongProject &project)
{
    if (project.schema_version < 2)
        project.schema_version = 2;
    if (project.title.empty())
        project.title = "Untitled project";
    const std::string src = project_effective_beat_source(project);
    project.beat_source = src;
    if (src == "none")
    {
        project.audio_path.clear();
        project.yt_video_id.clear();
        project.beat.id.clear();
        project.beat.url.clear();
    }
    else if (src == "local")
    {
        if (project.audio_path.empty())
            project.audio_path = project.beat.url;
        if (project.beat.url.empty())
            project.beat.url = project.audio_path;
        if (project.beat.id.empty())
            project.beat.id = project.audio_path;
    }
    else
    {
        if (project.yt_video_id.empty())
            project.yt_video_id = project.beat.id;
        if (project.beat.id.empty())
            project.beat.id = project.yt_video_id;
    }
    if (project.beat_title.empty())
        project.beat_title = project.beat.title;
    if (project.beat_artist.empty())
        project.beat_artist = project.beat.artist;
    if (project.thumbnail.empty())
        project.thumbnail = project.beat.thumbnail_url;
    if (project.duration_sec <= 0.0 && project.beat.duration_sec > 0)
        project.duration_sec = (double)project.beat.duration_sec;
    if (project.bpm_multiplier != 0.5 && project.bpm_multiplier != 1.0 &&
        project.bpm_multiplier != 2.0)
        project.bpm_multiplier = 1.0;
    if (project.snap_mode != "bar" && project.snap_mode != "beat" &&
        project.snap_mode != "off")
        project.snap_mode = project.snap ? "bar" : "off";
    project.snap = project.snap_mode != "off";
    if (project.pre_roll_mode < 0 || project.pre_roll_mode > 2)
        project.pre_roll_mode = 0;
    project.reaction_offset_ms =
        std::clamp(project.reaction_offset_ms, -1000, 1000);
    if (!project.loop_enabled || project.loop_a < 0.0 ||
        project.loop_b <= project.loop_a + 0.05)
    {
        if (project.loop_a < 0.0)
        {
            project.loop_a = -1.0;
            project.loop_b = -1.0;
        }
    }
    std::set<std::string> cue_ids;
    for (Cue &c : project.cues)
    {
        if (c.id.empty())
            c.id = new_studio_id("sec");
        cue_ids.insert(c.id);
        if (c.section_type.empty())
            c.section_type = c.type == 1 ? "Section"
                                         : (c.type == 2 ? "Note" : "Marker");
    }
    for (LyricLine &l : project.lyrics)
    {
        if (l.id.empty())
            l.id = new_studio_id("lyr");
        if (l.section_id.empty() && !l.cue_id.empty() &&
            cue_ids.count(l.cue_id))
            l.section_id = l.cue_id;
        if (l.cue_id.empty() && !l.section_id.empty() &&
            cue_ids.count(l.section_id))
            l.cue_id = l.section_id;
        if (l.start_sec < 0.0)
            l.start_sec = -1.0;
        if (l.end_sec < 0.0)
            l.end_sec = -1.0;
    }
    const double section_dur = project.duration_sec > 0.0
                                   ? project.duration_sec
                                   : (double)project.beat.duration_sec;
    studio_normalize_section_times(project, section_dur, 0.25);
}

void project_apply_beat(SongProject &project, const Track &beat, bool ytmusic_source,
                        const std::string &audio_path)
{
    project.beat = beat;
    project.audio_path.clear();
    project.yt_video_id.clear();
    if (ytmusic_source)
    {
        project.beat_source = "ytmusic";
        project.yt_video_id = beat.id;
    }
    else if (beat.id.empty() && audio_path.empty())
    {
        project.beat_source = "none";
    }
    else
    {
        project.beat_source = "local";
        project.audio_path = audio_path.empty() ? beat.url : audio_path;
        project.beat.url = project.audio_path;
    }
    project.beat_title = beat.title;
    project.beat_artist = beat.artist;
    project.thumbnail = beat.thumbnail_url;
    project.duration_sec = (double)beat.duration_sec;
    if (project.bpm <= 0.0)
        project.bpm = 0.0;
    project_normalize(project);
}

void project_remove_beat(SongProject &project)
{
    project.beat_source = "none";
    project.audio_path.clear();
    project.yt_video_id.clear();
    project.beat_title.clear();
    project.beat_artist.clear();
    project.thumbnail.clear();
    project.duration_sec = 0.0;
    project.beat = Track{};
    project.loop_enabled = false;
    project.loop_a = -1.0;
    project.loop_b = -1.0;
}

bool save_song_project(const SongProject &input)
{
    SongProject p = input;
    project_normalize(p);
    if (p.id.empty())
        return false;
    const std::string path = studio_project_path(p.id);
    if (!atomic_write_text(path, serialize_project(p)))
        return false;
    // Refresh the lightweight index cache on every save.
    std::vector<StudioProjectSummary> items = scan_project_summaries();
    write_index(items);
    return true;
}

bool studio_load_project_json(const std::string &json, SongProject &out)
{
    if (!parse_project_text(json, out))
        return false;
    if (out.id.empty())
        out.id = "imported_project";
    if (out.title.empty())
        out.title = "Untitled project";
    project_normalize(out);
    return true;
}

bool load_song_project(const std::string &project_id, SongProject &out)
{
    if (project_id.empty())
        return false;
    const std::string path = studio_project_path(project_id);
    SongProject p;
    bool loaded = false;
    {
        std::ifstream in(path, std::ios::binary);
        if (in.good())
        {
            std::string text((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
            loaded = parse_project_text(text, p);
        }
    }
    if (!loaded)
    {
        // Corrupt/main missing: recover a complete .tmp if present.
        std::ifstream in(path + ".tmp", std::ios::binary);
        if (in.good())
        {
            std::string text((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
            loaded = parse_project_text(text, p);
        }
    }
    if (!loaded)
        return false;
    if (p.id.empty())
        p.id = project_id;
    project_normalize(p);
    out = std::move(p);
    return true;
}

bool delete_song_project(const std::string &project_id)
{
    if (project_id.empty())
        return false;
    std::error_code ec;
    const std::string path = studio_project_path(project_id);
    const bool existed = fs::exists(path, ec);
    fs::remove(path, ec);
    fs::remove(path + ".tmp", ec);
    // NOTE: source audio (audio_path / beat.url) is intentionally never
    // touched: deleting a project only removes the project record.
    write_index(scan_project_summaries());
    return existed;
}

bool duplicate_song_project(const std::string &project_id,
                            const std::string &new_title, std::string &out_id)
{
    SongProject src;
    if (!load_song_project(project_id, src))
        return false;
    SongProject copy = src;
    const std::string key = copy.beat_source == "none"
                                ? std::string()
                                : (copy.beat_source == "local" ? "local_dup"
                                                               : copy.beat.id);
    copy.id = new_project_id(key);
    copy.title = new_title.empty()
                     ? (src.title.empty() ? "Untitled project" : src.title + " copy")
                     : new_title;
    const std::int64_t now = now_unix_sec();
    copy.created_at = now;
    copy.updated_at = now;
    copy.last_opened_at = 0;
    if (!save_song_project(copy))
        return false;
    out_id = copy.id;
    return true;
}

bool rename_song_project(const std::string &project_id,
                         const std::string &new_title)
{
    SongProject p;
    if (!load_song_project(project_id, p))
        return false;
    p.title = trim_ascii(new_title);
    if (p.title.empty())
        p.title = "Untitled project";
    project_touch_updated(p);
    return save_song_project(p);
}

StudioProjectSummary summarize_project(const SongProject &project)
{
    StudioProjectSummary s;
    s.id = project.id;
    s.title = project.title;
    s.artist = project.artist;
    s.beat_source = project_effective_beat_source(project);
    s.audio_path = project.audio_path;
    s.yt_video_id = project.yt_video_id;
    s.beat_title = project.beat_title.empty() ? project.beat.title
                                              : project.beat_title;
    s.beat_artist = project.beat_artist.empty() ? project.beat.artist
                                                : project.beat_artist;
    s.thumbnail = project.thumbnail.empty() ? project.beat.thumbnail_url
                                            : project.thumbnail;
    s.duration_sec = project.duration_sec > 0.0
                         ? project.duration_sec
                         : (double)project.beat.duration_sec;
    s.bpm = project.bpm;
    s.bpm_multiplier = project.bpm_multiplier;
    s.section_count = (int)project.cues.size();
    for (const LyricLine &l : project.lyrics)
    {
        if (studio_text_is_section_header(l.text))
            continue;
        ++s.total_lines;
        if (l.start_sec >= 0.0)
            ++s.timed_lines;
    }
    s.beatless = !project_has_beat(project);
    s.missing_beat = project_beat_missing(project);
    s.created_at = project.created_at;
    s.updated_at = project.updated_at;
    s.last_opened_at = project.last_opened_at;
    return s;
}

std::vector<StudioProjectSummary> load_project_index(bool force_rebuild)
{
    std::vector<StudioProjectSummary> items;
    if (!force_rebuild)
    {
        JVal root;
        if (parse_json_file(studio_project_index_path(), root) &&
            root.type == JVal::Obj)
        {
            const JVal *arr = root.get("projects");
            if (arr && arr->type == JVal::Arr)
            {
                bool valid = true;
                for (const JVal &v : arr->items())
                {
                    StudioProjectSummary s;
                    if (!parse_summary(v, s))
                    {
                        valid = false;
                        break;
                    }
                    items.push_back(std::move(s));
                }
                if (valid)
                {
                    // Verify files still exist; a stale index triggers rebuild.
                    bool all_exist = true;
                    for (const auto &s : items)
                    {
                        std::error_code ec;
                        if (!fs::is_regular_file(studio_project_path(s.id), ec))
                        {
                            all_exist = false;
                            break;
                        }
                    }
                    if (all_exist)
                        return items;
                }
            }
        }
    }
    rebuild_project_index(&items);
    return items;
}

bool rebuild_project_index(std::vector<StudioProjectSummary> *out)
{
    std::vector<StudioProjectSummary> items = scan_project_summaries();
    sort_summaries(items, "recent");
    if (out)
        *out = items;
    return write_index(items);
}

std::vector<StudioProjectSummary> search_projects(const std::string &query,
                                                  const std::string &sort_mode)
{
    const std::string needle = lower_ascii(trim_ascii(query));
    std::vector<StudioProjectSummary> items;
    std::error_code ec;
    const fs::path dir = studio_projects_dir();
    if (fs::is_directory(dir, ec))
    {
        for (const auto &entry : fs::directory_iterator(dir, ec))
        {
            if (ec)
                break;
            if (!entry.is_regular_file(ec))
                continue;
            const fs::path &path = entry.path();
            const std::string name = path.filename().string();
            if (path.extension() != ".json" || name == "index.json" ||
                name.size() < 12 ||
                name.compare(name.size() - 12, 13, ".studio.json") != 0)
                continue;
            const std::string id = name.substr(0, name.size() - 12);
            SongProject p;
            if (!load_song_project(id, p))
                continue;
            if (!query_matches_project(p, needle))
                continue;
            items.push_back(summarize_project(p));
        }
    }
    sort_summaries(items, sort_mode);
    return items;
}

std::vector<StudioProjectSummary> list_all_projects(const std::string &sort_mode)
{
    std::vector<StudioProjectSummary> items = load_project_index(false);
    sort_summaries(items, sort_mode);
    return items;
}

bool load_latest_song_project(SongProject &out)
{
    std::vector<StudioProjectSummary> items = load_project_index(false);
    sort_summaries(items, "recent");
    for (const auto &s : items)
        if (load_song_project(s.id, out))
            return true;
    return false;
}

std::vector<std::pair<std::string, std::string>> list_projects_for_beat(
    const std::string &beat_id)
{
    std::vector<std::pair<std::string, std::string>> out;
    if (beat_id.empty())
        return out;
    std::error_code ec;
    const fs::path dir = studio_projects_dir();
    if (!fs::is_directory(dir, ec))
        return out;
    for (const auto &entry : fs::directory_iterator(dir, ec))
    {
        if (ec)
            break;
        if (!entry.is_regular_file(ec))
            continue;
        const std::string name = entry.path().filename().string();
        if (entry.path().extension() != ".json" || name == "index.json" ||
            name.size() < 12 ||
            name.compare(name.size() - 12, 13, ".studio.json") != 0)
            continue;
        SongProject p;
        if (!load_song_project(name.substr(0, name.size() - 12), p))
            continue;
        if (p.beat.id != beat_id && p.audio_path != beat_id &&
            p.yt_video_id != beat_id && p.beat.url != beat_id)
            continue;
        out.emplace_back(p.id, p.title);
    }
    std::sort(out.begin(), out.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    return out;
}

void migrate_legacy_projects()
{
    std::error_code ec;
    const fs::path dir = studio_projects_dir();
    fs::create_directories(dir, ec);
    if (fs::exists(studio_legacy_marker_path(), ec))
        return;
    for (const auto &entry : fs::directory_iterator(dir, ec))
    {
        if (ec)
            break;
        if (!entry.is_regular_file(ec))
            continue;
        if (entry.path().extension() != ".cfproj")
            continue;
        const std::string id = entry.path().stem().string();
        if (id.empty() || fs::exists(studio_project_path(id), ec))
            continue;
        SongProject p;
        if (!load_legacy_cfproj(entry.path().string(), p))
            continue;
        p.id = id;
        if (p.title.empty())
            p.title = p.beat.title.empty() ? "Untitled project" : p.beat.title;
        project_normalize(p);
        atomic_write_text(studio_project_path(p.id), serialize_project(p));
        // The original .cfproj is left untouched as a backup.
    }
    atomic_write_text(studio_legacy_marker_path(), "1\n");
    write_index(scan_project_summaries());
}

// ---------------------------------------------------------------------
// Templates + Write <-> Time reconciliation
// ---------------------------------------------------------------------
std::vector<std::string> studio_template_headers(const std::string &template_id)
{
    if (template_id == "standard")
        return {"[Intro]", "[Verse 1]", "[Hook]", "[Verse 2]", "[Hook]", "[Outro]"};
    if (template_id == "freestyle")
        return {"[Verse 1]", "[Hook]"};
    return {};
}

bool studio_text_is_section_header(const std::string &text,
                                   std::string *section_name)
{
    const std::string t = trim_ascii(text);
    if (t.size() < 3 || t.front() != '[' || t.back() != ']')
        return false;
    std::string inside = trim_ascii(t.substr(1, t.size() - 2));
    if (inside.empty())
        return false;
    // Ignore embedded [bg:...] span notation if it somehow appears.
    if (lower_ascii(inside).rfind("bg:", 0) == 0)
        return false;
    if (section_name)
        *section_name = inside;
    return true;
}

std::string studio_section_type_from_header(const std::string &header)
{
    std::string name = header;
    studio_text_is_section_header(header, &name);
    const std::string low = lower_ascii(trim_ascii(name));
    if (low.rfind("intro", 0) == 0)
        return "Intro";
    if (low.rfind("verse", 0) == 0)
        return "Verse";
    if (low.rfind("pre", 0) == 0)
        return "Pre";
    if (low.rfind("hook", 0) == 0 || low.rfind("chorus", 0) == 0)
        return "Hook";
    if (low.rfind("bridge", 0) == 0)
        return "Bridge";
    if (low.rfind("outro", 0) == 0)
        return "Outro";
    return "Custom";
}

std::string studio_build_write_text(const SongProject &project)
{
    std::string out;
    for (std::size_t i = 0; i < project.lyrics.size(); ++i)
    {
        if (i)
            out.push_back('\n');
        out += project.lyrics[i].text;
    }
    return out;
}

StudioWriteStats studio_write_stats(const std::string &write_text)
{
    StudioWriteStats stats;
    std::size_t pos = 0;
    while (pos <= write_text.size())
    {
        const std::size_t nl = write_text.find('\n', pos);
        const std::size_t end = nl == std::string::npos ? write_text.size() : nl;
        const std::string line = write_text.substr(pos, end - pos);
        if (!studio_text_is_section_header(line))
        {
            ++stats.lines;
            stats.syllables += studio_count_syllables_utf8(line);
        }
        if (nl == std::string::npos)
            break;
        pos = nl + 1;
    }
    return stats;
}

void studio_apply_template(SongProject &project, const std::string &template_id)
{
    std::vector<std::string> headers = studio_template_headers(template_id);
    project.lyrics.clear();
    for (const std::string &h : headers)
    {
        LyricLine l;
        l.id = new_studio_id("lyr");
        l.text = h;
        project.lyrics.push_back(std::move(l));
    }
}

std::vector<std::string> studio_find_missing_sections(
    const std::string &text, const SongProject &project)
{
    std::vector<std::string> missing;
    std::set<std::string> have;
    for (const Cue &c : project.cues)
        have.insert(lower_ascii(trim_ascii(c.label)));
    std::size_t pos = 0;
    while (pos <= text.size())
    {
        std::size_t e = text.find('\n', pos);
        if (e == std::string::npos)
            e = text.size();
        std::string name;
        if (studio_text_is_section_header(text.substr(pos, e - pos), &name))
        {
            const std::string key = lower_ascii(trim_ascii(name));
            if (!key.empty() && have.find(key) == have.end())
            {
                bool dup = false;
                for (const std::string &m : missing)
                    if (lower_ascii(trim_ascii(m)) == key)
                        dup = true;
                if (!dup)
                    missing.push_back(trim_ascii(name));
            }
        }
        pos = e + 1;
    }
    return missing;
}

namespace
{
double line_similarity(const std::string &a, const std::string &b)
{
    const std::string x = normalize_match_text(a);
    const std::string y = normalize_match_text(b);
    if (x == y)
        return 1.0;
    if (x.empty() || y.empty())
        return 0.0;
    const std::size_t n = x.size(), m = y.size();
    if (n > 512 || m > 512)
        return 0.0;
    std::vector<int> prev(m + 1), cur(m + 1);
    for (std::size_t j = 0; j <= m; ++j)
        prev[j] = (int)j;
    for (std::size_t i = 1; i <= n; ++i)
    {
        cur[0] = (int)i;
        for (std::size_t j = 1; j <= m; ++j)
        {
            const int cost = x[i - 1] == y[j - 1] ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1,
                               prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    const int dist = prev[m];
    const std::size_t longest = std::max(n, m);
    return 1.0 - (double)dist / (double)longest;
}
} // namespace

bool studio_reconcile_write_text(SongProject &project, const std::string &text,
                                 std::vector<std::string> *missing_sections)
{
    struct Entry
    {
        std::string text;
        bool header = false;
        std::string header_name;
    };
    std::vector<Entry> entries;
    std::size_t pos = 0;
    while (pos <= text.size())
    {
        std::size_t e = text.find('\n', pos);
        if (e == std::string::npos)
            e = text.size();
        std::string piece = text.substr(pos, e - pos);
        if (!piece.empty() && piece.back() == '\r')
            piece.pop_back();
        const std::string trimmed = trim_ascii(piece);
        if (!trimmed.empty())
        {
            Entry en;
            en.text = trimmed;
            std::string name;
            if (studio_text_is_section_header(trimmed, &name))
            {
                en.header = true;
                en.header_name = trim_ascii(name);
            }
            entries.push_back(std::move(en));
        }
        if (e == text.size())
            break;
        pos = e + 1;
    }

    // Split old project lines into old content lines (headers are structural,
    // not lyric lines for timestamp matching).
    std::vector<const LyricLine *> old_content;
    for (const LyricLine &l : project.lyrics)
        if (!studio_text_is_section_header(l.text) &&
            !trim_ascii(l.text).empty())
            old_content.push_back(&l);

    std::vector<int> new_content_indices;
    for (int i = 0; i < (int)entries.size(); ++i)
        if (!entries[(std::size_t)i].header)
            new_content_indices.push_back(i);

    const int nold = (int)old_content.size();
    const int nnew = (int)new_content_indices.size();

    // Sequence alignment: exact/near-match is cheap; insert/delete cost 1 each;
    // dissimilar lines are never matched.
    std::vector<std::vector<double>> dp((std::size_t)(nold + 1),
                                        std::vector<double>((std::size_t)(nnew + 1), 0.0));
    std::vector<std::vector<unsigned char>> back((std::size_t)(nold + 1),
                                                  std::vector<unsigned char>(
                                                      (std::size_t)(nnew + 1), 0));
    for (int i = 0; i <= nold; ++i)
    {
        dp[(std::size_t)i][0] = (double)i;
        back[(std::size_t)i][0] = 1; // delete old
    }
    for (int j = 0; j <= nnew; ++j)
    {
        dp[0][(std::size_t)j] = (double)j;
        back[0][(std::size_t)j] = 2; // insert new
    }
    for (int i = 1; i <= nold; ++i)
    {
        for (int j = 1; j <= nnew; ++j)
        {
            double best = dp[(std::size_t)(i - 1)][(std::size_t)j] + 1.0;
            unsigned char dir = 1;
            const double ins = dp[(std::size_t)i][(std::size_t)(j - 1)] + 1.0;
            if (ins < best)
            {
                best = ins;
                dir = 2;
            }
            const std::string &a = old_content[(std::size_t)(i - 1)]->text;
            const std::string &b =
                entries[(std::size_t)new_content_indices[(std::size_t)(j - 1)]].text;
            const double sim = line_similarity(a, b);
            if (sim >= 0.45)
            {
                const double mcost =
                    dp[(std::size_t)(i - 1)][(std::size_t)(j - 1)] +
                    (1.0 - sim) * 0.9;
                if (mcost < best)
                {
                    best = mcost;
                    dir = 0; // match
                }
            }
            dp[(std::size_t)i][(std::size_t)j] = best;
            back[(std::size_t)i][(std::size_t)j] = dir;
        }
    }
    std::vector<int> old_for_new((std::size_t)nnew, -1);
    int i = nold, j = nnew;
    while (i > 0 || j > 0)
    {
        const unsigned char dir = back[(std::size_t)i][(std::size_t)j];
        if (i > 0 && j > 0 && dir == 0)
        {
            old_for_new[(std::size_t)(j - 1)] = i - 1;
            --i;
            --j;
        }
        else if (i > 0 && (j == 0 || dir == 1))
            --i;
        else
            --j;
    }

    // Map section names (case-insensitive) to existing cues.
    std::map<std::string, std::string> section_by_name;
    for (const Cue &c : project.cues)
        section_by_name[lower_ascii(trim_ascii(c.label))] = c.id;

    std::vector<LyricLine> result;
    result.reserve(entries.size());
    std::string current_section;
    bool have_header = false;
    std::vector<std::string> missing;
    int content_idx = 0;
    for (Entry &en : entries)
    {
        if (en.header)
        {
            have_header = true;
            const std::string key = lower_ascii(trim_ascii(en.header_name));
            auto it = section_by_name.find(key);
            current_section = it == section_by_name.end() ? std::string() : it->second;
            if (it == section_by_name.end())
            {
                bool dup = false;
                for (const std::string &m : missing)
                    if (lower_ascii(trim_ascii(m)) == key)
                        dup = true;
                if (!dup)
                    missing.push_back(en.header_name);
            }
            LyricLine h;
            h.id = new_studio_id("hdr");
            h.text = en.text;
            h.start_sec = -1.0;
            h.end_sec = -1.0;
            if (!current_section.empty())
                h.section_id = current_section;
            result.push_back(std::move(h));
            continue;
        }
        LyricLine l;
        const int oi = content_idx < nnew ? old_for_new[(std::size_t)content_idx] : -1;
        if (oi >= 0)
            l = *old_content[(std::size_t)oi];
        else
            l.id = new_studio_id("lyr");
        l.text = en.text;
        if (have_header)
        {
            l.section_id = current_section;
            l.cue_id = current_section;
        }
        else if (l.section_id.empty())
        {
            l.cue_id.clear();
        }
        result.push_back(std::move(l));
        ++content_idx;
    }
    project.lyrics = std::move(result);
    if (missing_sections)
        *missing_sections = std::move(missing);
    return true;
}

// ---------------------------------------------------------------------
// Pure timing / text helpers
// ---------------------------------------------------------------------
double studio_effective_bpm(double base_bpm, double multiplier)
{
    if (!std::isfinite(base_bpm) || base_bpm <= 0.0)
        return 0.0;
    if (!std::isfinite(multiplier) || multiplier <= 0.0)
        multiplier = 1.0;
    return base_bpm * multiplier;
}

double studio_beat_duration(double base_bpm, double multiplier)
{
    const double bpm = studio_effective_bpm(base_bpm, multiplier);
    return bpm > 0.0 ? 60.0 / bpm : 0.0;
}

double studio_bar_duration(double base_bpm, double multiplier)
{
    const double beat = studio_beat_duration(base_bpm, multiplier);
    return beat > 0.0 ? beat * 4.0 : 0.0;
}

double studio_pre_roll_seconds(int pre_roll_mode, double base_bpm,
                               double multiplier)
{
    if (pre_roll_mode == 1)
        return studio_bar_duration(base_bpm, multiplier);
    if (pre_roll_mode == 2)
        return 2.0;
    return 0.0;
}

double studio_apply_reaction_offset(double t, int offset_ms)
{
    if (!std::isfinite(t))
        t = 0.0;
    return std::max(0.0, t + (double)offset_ms / 1000.0);
}

double studio_snap_time(double t, double base_bpm, double multiplier,
                        const std::string &snap_mode, double bar_origin)
{
    if (!std::isfinite(t) || t < 0.0)
        t = 0.0;
    if (snap_mode == "off")
        return t;
    const double beat = studio_beat_duration(base_bpm, multiplier);
    if (!(beat > 0.0))
        return t;
    double step = snap_mode == "bar" ? beat * 4.0 : beat;
    if (!(step > 0.0))
        return t;
    const double rel = t - bar_origin;
    const double snapped = bar_origin + std::round(rel / step) * step;
    return std::max(0.0, snapped);
}

std::string studio_format_clock(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    // Match the bottom player bar (truncating seconds, not rounding).
    const int total = (int)seconds;
    const int m = total / 60;
    const int s = total % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d", m, s);
    return std::string(buf);
}

bool studio_follow_after_transport(bool current_follow)
{
    // Transport / play-pause / stamping never owns the Follow preference.
    return current_follow;
}

bool studio_follow_after_manual_waveform(bool current_follow)
{
    (void)current_follow;
    // Any manual waveform pan / zoom / scrub detaches from the playhead.
    return false;
}

bool studio_should_render_smooth(bool studio_active, bool audio_playing,
                                 bool recent_interaction, bool waveform_settling,
                                 bool modal_open)
{
    if (!studio_active)
        return false;
    return audio_playing || recent_interaction || waveform_settling || modal_open;
}

double studio_clamp_section_time(const SongProject &project,
                                 const std::string &section_id,
                                 double proposed_time, double duration,
                                 double min_gap)
{
    if (!std::isfinite(proposed_time))
        proposed_time = 0.0;
    if (!std::isfinite(duration) || duration < 0.0)
        duration = 0.0;
    if (!std::isfinite(min_gap) || min_gap < 0.0)
        min_gap = 0.0;
    const double max_t = duration > 0.0 ? duration : std::max(0.0, proposed_time);
    std::vector<const Cue *> order;
    order.reserve(project.cues.size());
    for (const Cue &c : project.cues)
        order.push_back(&c);
    std::stable_sort(order.begin(), order.end(), [](const Cue *a, const Cue *b) {
        if (a->time != b->time)
            return a->time < b->time;
        return a->id < b->id;
    });
    std::size_t pos = order.size();
    for (std::size_t i = 0; i < order.size(); ++i)
        if (order[i]->id == section_id)
        {
            pos = i;
            break;
        }
    if (pos == order.size())
        return std::clamp(proposed_time, 0.0, max_t);
    double lo = 0.0;
    double hi = max_t;
    if (pos > 0)
        lo = std::max(0.0, order[pos - 1]->time + min_gap);
    if (pos + 1 < order.size())
        hi = std::min(max_t, order[pos + 1]->time - min_gap);
    lo = std::clamp(lo, 0.0, max_t);
    hi = std::clamp(hi, lo, max_t);
    return std::clamp(proposed_time, lo, hi);
}

void studio_normalize_section_times(SongProject &project, double duration,
                                    double min_gap)
{
    if (project.cues.empty())
        return;
    if (!std::isfinite(duration) || duration < 0.0)
        duration = 0.0;
    if (!std::isfinite(min_gap) || min_gap < 0.0)
        min_gap = 0.0;
    std::stable_sort(project.cues.begin(), project.cues.end(),
                     [](const Cue &a, const Cue &b) {
                         if (a.time != b.time)
                             return a.time < b.time;
                         return a.id < b.id;
                     });
    for (Cue &c : project.cues)
    {
        if (!std::isfinite(c.time))
            c.time = 0.0;
        c.time = duration > 0.0 ? std::clamp(c.time, 0.0, duration)
                                : std::max(0.0, c.time);
    }
    for (std::size_t i = 1; i < project.cues.size(); ++i)
    {
        const double floor_t = project.cues[i - 1].time + min_gap;
        if (project.cues[i].time < floor_t)
            project.cues[i].time = floor_t;
    }
    if (duration > 0.0 && project.cues.back().time > duration)
    {
        project.cues.back().time = duration;
        for (int i = (int)project.cues.size() - 2; i >= 0; --i)
        {
            const double limit = project.cues[(std::size_t)i + 1].time - min_gap;
            if (project.cues[(std::size_t)i].time > limit)
                project.cues[(std::size_t)i].time = limit;
        }
        if (project.cues.front().time < 0.0)
        {
            // Not enough room for every gap: distribute evenly and clamp.
            const double n = (double)project.cues.size();
            for (std::size_t i = 0; i < project.cues.size(); ++i)
                project.cues[i].time =
                    n > 1.0 ? std::clamp(duration * (double)i / (n - 1.0), 0.0,
                                         duration)
                            : 0.0;
        }
    }
    std::stable_sort(project.cues.begin(), project.cues.end(),
                     [](const Cue &a, const Cue &b) {
                         if (a.time != b.time)
                             return a.time < b.time;
                         return a.id < b.id;
                     });
}

bool studio_section_is_active_loop(const SongProject &project,
                                   const std::string &section_id)
{
    if (!project.loop_enabled || section_id.empty())
        return false;
    for (const Cue &c : project.cues)
        if (c.id == section_id)
            return std::fabs(project.loop_a - c.time) < 0.08 &&
                   project.loop_b > project.loop_a + 0.05;
    return false;
}

bool studio_line_has_captured_end(const LyricLine &line,
                                  double next_start_sec)
{
    if (!std::isfinite(line.start_sec) || !std::isfinite(line.end_sec))
        return false;
    if (line.end_sec <= line.start_sec + 0.05)
        return false;
    if (std::isfinite(next_start_sec) && next_start_sec > line.start_sec + 0.05 &&
        std::fabs(line.end_sec - next_start_sec) < 0.02)
        return false;
    return true;
}

Lyrics studio_preview_lyrics(const SongProject &project)
{
    Lyrics out;
    out.ok = true;
    out.synced = true;
    out.source = "Studio";
    out.has_real_end_times = false;
    std::vector<double> next_starts;
    for (const LyricLine &l : project.lyrics)
    {
        if (!studio_text_is_section_header(l.text) && l.start_sec >= 0.0)
            next_starts.push_back(l.start_sec);
    }
    std::size_t timed_pos = 0;
    for (const LyricLine &l : project.lyrics)
    {
        if (studio_text_is_section_header(l.text) || l.start_sec < 0.0)
            continue;
        const double next_start =
            timed_pos + 1 < next_starts.size() ? next_starts[timed_pos + 1] : -1.0;
        const bool has_end = studio_line_has_captured_end(l, next_start);
        out.lines.push_back(l.text);
        out.times.push_back((int)std::lround(l.start_sec * 1000.0));
        RichLyricLine rl;
        rl.text = l.text;
        rl.start_ms = (int)std::lround(l.start_sec * 1000.0);
        rl.end_ms = has_end ? (int)std::lround(l.end_sec * 1000.0) : rl.start_ms;
        rl.is_line_only = !has_end;
        rl.has_real_end_times = has_end;
        if (has_end)
        {
            LyricWord w;
            w.text = l.text;
            w.start_ms = rl.start_ms;
            w.end_ms = rl.end_ms;
            rl.words.push_back(w);
            out.has_real_end_times = true;
        }
        out.rich.push_back(std::move(rl));
        ++timed_pos;
    }
    out.is_line_only = out.synced && !out.has_real_end_times;
    return out;
}

double studio_resolve_duration_sec(double mpv_duration,
                                   double analysis_duration,
                                   double project_duration,
                                   double beat_duration)
{
    if (std::isfinite(mpv_duration) && mpv_duration > 0.0)
        return mpv_duration;
    if (std::isfinite(analysis_duration) && analysis_duration > 0.0)
        return analysis_duration;
    if (std::isfinite(project_duration) && project_duration > 0.0)
        return project_duration;
    if (std::isfinite(beat_duration) && beat_duration > 0.0)
        return beat_duration;
    return 0.0;
}

double studio_wave_time_to_x(double time_sec, double view_time_sec,
                             double pixels_per_second, double playhead_x)
{
    if (!std::isfinite(time_sec) || !std::isfinite(view_time_sec) ||
        !std::isfinite(pixels_per_second))
        return playhead_x;
    return playhead_x + (time_sec - view_time_sec) * pixels_per_second;
}

float studio_topbar_title_budget(float total_width, float fixed_before_title,
                                 float saved_width, float gap_before_saved,
                                 float controls_after_saved)
{
    const float budget = total_width - fixed_before_title - saved_width -
                         gap_before_saved - controls_after_saved;
    return std::max(0.0f, budget);
}

std::vector<StudioGridLine> studio_build_beat_grid(
    double base_bpm, double bpm_multiplier, double first_beat_sec,
    double duration, double view_start, double view_end,
    double pixels_per_second, int beats_per_bar,
    const std::vector<double> *detected_beats,
    const std::vector<double> *detected_downbeats)
{
    std::vector<StudioGridLine> out;
    if (beats_per_bar <= 0)
        beats_per_bar = 4;
    if (!std::isfinite(view_start) || !std::isfinite(view_end) ||
        !std::isfinite(pixels_per_second) || pixels_per_second <= 0.0)
        return out;
    if (view_end < view_start)
        std::swap(view_start, view_end);
    if (std::isfinite(duration) && duration > 0.0)
    {
        view_start = std::clamp(view_start, 0.0, duration);
        view_end = std::clamp(view_end, 0.0, duration);
    }
    if (view_end <= view_start)
        return out;
    if (!std::isfinite(first_beat_sec))
        first_beat_sec = 0.0;
    if (std::fabs(bpm_multiplier - 1.0) < 0.01 && detected_beats &&
        !detected_beats->empty())
    {
        // Preserve real detected beats at 1x instead of replacing them with a
        // synthetic uniform grid.
        std::vector<double> beats = *detected_beats;
        std::sort(beats.begin(), beats.end());
        double beat_period = 0.0;
        for (std::size_t i = 1; i < beats.size(); ++i)
            if (beats[i] > beats[i - 1] + 1e-4)
            {
                beat_period = beats[i] - beats[i - 1];
                break;
            }
        const double beat_px = beat_period * pixels_per_second;
        const bool show_sub = beat_px >= 12.0;
        const double bar_px = beat_px * (double)beats_per_bar;
        const int label_stride =
            std::max(1, (int)std::ceil(28.0 / std::max(0.001, bar_px)));
        int beat_in_bar = 0;
        int bar_number = 0;
        for (double t : beats)
        {
            if (t < view_start - 1.0e-6 || t > view_end + 1.0e-6)
                continue;
            if (std::isfinite(duration) && duration > 0.0 &&
                (t < 0.0 || t > duration))
                continue;
            bool downbeat = false;
            if (detected_downbeats && !detected_downbeats->empty())
            {
                for (double db : *detected_downbeats)
                    if (std::fabs(db - t) < 0.02)
                    {
                        downbeat = true;
                        break;
                    }
            }
            else
                downbeat = beat_in_bar == 0;
            const bool is_sub = !downbeat;
            if (is_sub && !show_sub)
            {
                beat_in_bar = (beat_in_bar + 1) % beats_per_bar;
                continue;
            }
            if (downbeat)
            {
                ++bar_number;
                beat_in_bar = 0;
            }
            StudioGridLine g;
            g.time = t;
            g.beat_index = (int)out.size();
            g.bar_number = std::max(1, bar_number);
            g.beat_in_bar = downbeat ? 0 : (beat_in_bar == 0 ? 1 : beat_in_bar);
            g.downbeat = downbeat;
            g.sub_beat = is_sub;
            g.show_bar_label =
                downbeat && ((g.bar_number - 1) % label_stride == 0);
            out.push_back(g);
            beat_in_bar = (beat_in_bar + 1) % beats_per_bar;
        }
        return out;
    }

    const double effective_bpm = studio_effective_bpm(base_bpm, bpm_multiplier);
    if (!std::isfinite(effective_bpm) || effective_bpm <= 0.0)
        return out;
    const double beat_period = 60.0 / effective_bpm;
    if (beat_period <= 0.0 || !std::isfinite(beat_period))
        return out;
    const double beat_px = beat_period * pixels_per_second;
    const bool show_sub = beat_px >= 12.0;
    const double bar_px = beat_px * (double)beats_per_bar;
    const int label_stride =
        std::max(1, (int)std::ceil(28.0 / std::max(0.001, bar_px)));
    const double rel = (view_start - first_beat_sec) / beat_period;
    long long n = (long long)std::ceil(rel - 1.0e-9);
    if (n < 0)
        n = 0;
    for (long long guard = 0; guard < 20000; ++guard, ++n)
    {
        const double t = first_beat_sec + (double)n * beat_period;
        if (t > view_end + 1.0e-6)
            break;
        if (t < view_start - 1.0e-6)
            continue;
        if (std::isfinite(duration) && duration > 0.0 &&
            (t < 0.0 || t > duration))
            continue;
        const int beat_in_bar =
            (int)(((n % beats_per_bar) + beats_per_bar) % beats_per_bar);
        const bool downbeat = beat_in_bar == 0;
        if (!downbeat && !show_sub)
            continue;
        StudioGridLine g;
        g.time = t;
        g.beat_index = (int)n;
        g.bar_number = (int)(n / beats_per_bar) + 1;
        g.beat_in_bar = beat_in_bar;
        g.downbeat = downbeat;
        g.sub_beat = !downbeat;
        g.show_bar_label =
            downbeat &&
            ((g.bar_number - 1) % label_stride == 0);
        out.push_back(g);
    }
    return out;
}

int studio_count_syllables_utf8(const std::string &text)
{
    auto is_letter_cp = [](std::uint32_t cp) -> bool {
        if (cp < 0x80)
            return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
        // Latin extended, Cyrillic, Greek, Arabic, Devanagari, CJK etc.
        if ((cp >= 0x00C0 && cp <= 0x024F) ||
            (cp >= 0x0370 && cp <= 0x03FF) ||
            (cp >= 0x0400 && cp <= 0x052F) ||
            (cp >= 0x0590 && cp <= 0x05FF) ||
            (cp >= 0x0600 && cp <= 0x06FF) ||
            (cp >= 0x0900 && cp <= 0x097F) ||
            (cp >= 0x3040 && cp <= 0x30FF) ||
            (cp >= 0x4E00 && cp <= 0x9FFF) ||
            (cp >= 0xAC00 && cp <= 0xD7AF))
            return true;
        return false;
    };
    auto is_vowel_cp = [](std::uint32_t cp) -> bool {
        if (cp >= 'A' && cp <= 'Z')
            cp = cp - 'A' + 'a';
        // Latin (incl. Romanian Äƒ Ã¢ Ã®, y treated as vowel for rhythm).
        switch (cp)
        {
        case 'a': case 'e': case 'i': case 'o': case 'u': case 'y':
        case 0x00E0: case 0x00E1: case 0x00E2: case 0x00E4: case 0x00E5:
        case 0x00E8: case 0x00E9: case 0x00EA: case 0x00EB:
        case 0x00EC: case 0x00ED: case 0x00EE: case 0x00EF:
        case 0x00F2: case 0x00F3: case 0x00F4: case 0x00F6: case 0x00F8:
        case 0x00F9: case 0x00FA: case 0x00FB: case 0x00FC: case 0x00FD:
        case 0x0103: // Äƒ (Ã¢/Ã® already covered above)
        // Cyrillic vowels (Russian/Ukrainian/Serbian etc.)
        case 0x0430: case 0x0435: case 0x0451: case 0x0438: case 0x043E:
        case 0x0443: case 0x044B: case 0x044D: case 0x044E: case 0x044F:
        case 0x0456: case 0x0457: case 0x0454: case 0x0452:
            return true;
        default:
            return false;
        }
    };
    int syllables = 0;
    int word_syl = 0;
    bool word_has_letter = false;
    bool in_vowel = false;
    auto flush_word = [&]() {
        if (word_has_letter)
            syllables += std::max(1, word_syl);
        word_syl = 0;
        word_has_letter = false;
        in_vowel = false;
    };
    std::size_t i = 0;
    while (i < text.size())
    {
        const std::uint32_t cp = utf8_next(text, i);
        if (!is_letter_cp(cp))
        {
            // Apostrophe keeps a word together (don't / can't / I'm).
            if (cp != '\'' && cp != 0x2019)
                flush_word();
            continue;
        }
        word_has_letter = true;
        const bool vowel = is_vowel_cp(cp);
        if (vowel && !in_vowel)
            ++word_syl;
        in_vowel = vowel;
    }
    flush_word();
    return syllables;
}

std::string studio_format_lrc_time(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    const long long total_cs = (long long)std::floor(seconds * 100.0 + 1e-6);
    const long long m = total_cs / 6000;
    const long long s = (total_cs / 100) % 60;
    const long long cs = total_cs % 100;
    char buf[40];
    std::snprintf(buf, sizeof(buf), "[%02lld:%02lld.%02lld]", m, s, cs);
    return std::string(buf);
}

std::string studio_export_lrc(const SongProject &project)
{
    std::string out;
    double prev = -1.0;
    for (const LyricLine &l : project.lyrics)
    {
        if (studio_text_is_section_header(l.text))
            continue;
        if (l.start_sec < 0.0)
            continue;
        double t = std::max(0.0, l.start_sec);
        if (prev >= 0.0 && t < prev)
            t = prev;
        prev = t;
        out += studio_format_lrc_time(t);
        out += l.text;
        out += "\n";
    }
    return out;
}

std::string studio_export_plain(const SongProject &project,
                                bool include_section_headers)
{
    std::string out;
    for (const LyricLine &l : project.lyrics)
    {
        const bool hdr = studio_text_is_section_header(l.text);
        if (hdr && !include_section_headers)
            continue;
        if (l.text.empty())
            continue;
        out += l.text;
        out += "\n";
    }
    return out;
}

std::string studio_project_json(const SongProject &project)
{
    SongProject p = project;
    project_normalize(p);
    return serialize_project(p);
}

std::string studio_relative_time(std::int64_t epoch_sec, std::int64_t now_sec)
{
    if (epoch_sec <= 0)
        return "never";
    const std::int64_t d = std::max<std::int64_t>(0, now_sec - epoch_sec);
    if (d < 60)
        return "just now";
    if (d < 3600)
        return std::to_string(d / 60) + "m ago";
    if (d < 86400)
        return std::to_string(d / 3600) + "h ago";
    return std::to_string(d / 86400) + "d ago";
}

std::string studio_new_project_title(const std::string &typed,
                                     bool user_edited_title,
                                     const std::string &beat_title)
{
    (void)user_edited_title;
    const std::string t = trim_ascii(typed);
    if (!t.empty())
        return t;
    const std::string b = trim_ascii(beat_title);
    if (!b.empty())
        return b;
    return "Untitled project";
}

bool studio_modal_blocks_studio_shortcuts(const StudioModalState &state)
{
    return state.any();
}

void studio_history_push(std::vector<SongProject> &undo,
                         std::vector<SongProject> &redo,
                         const SongProject &before, std::size_t cap)
{
    undo.push_back(before);
    if (cap > 0 && undo.size() > cap)
        undo.erase(undo.begin(), undo.begin() + (std::ptrdiff_t)(undo.size() - cap));
    redo.clear();
}

bool studio_history_undo(std::vector<SongProject> &undo,
                         std::vector<SongProject> &redo, SongProject &current)
{
    if (undo.empty())
        return false;
    redo.push_back(current);
    current = std::move(undo.back());
    undo.pop_back();
    return true;
}

bool studio_history_redo(std::vector<SongProject> &undo,
                         std::vector<SongProject> &redo, SongProject &current)
{
    if (redo.empty())
        return false;
    undo.push_back(current);
    current = std::move(redo.back());
    redo.pop_back();
    return true;
}
