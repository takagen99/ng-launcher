/* Launcher settings (see settings.h). Plain "key=value" files, written atomically. */
#include "settings.h"
#include "platform.h"

#include <SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <climits>
#include <sys/stat.h>

extern "C" void ngl_input_defaults(NglInputMap *m)
{
    static const int keys[2][NGI_COUNT] = {
        { SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
          SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F, SDL_SCANCODE_RETURN, SDL_SCANCODE_BACKSPACE,
          0, 0, 0, 0, SDL_SCANCODE_5 },
        { SDL_SCANCODE_I, SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_L,
          SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9, SDL_SCANCODE_0, SDL_SCANCODE_2, SDL_SCANCODE_3,
          0, 0, 0, 0, SDL_SCANCODE_6 },
    };
    static const int pad[NGI_COUNT] = {
        SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
        SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_Y,
        SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_BACK,
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_LEFTSHOULDER, NGI_PAD_NONE, NGI_PAD_NONE,
        NGI_PAD_NONE,   /* COIN: in arcade mode SELECT inserts coins too */
    };
    for (int p = 0; p < 2; p++)
        for (int i = 0; i < NGI_COUNT; i++) { m->key[p][i] = keys[p][i]; m->pad[p][i] = pad[i]; }
}

namespace ngl {

/* "82,81,80,..." <-> one row of the input map */
static void parse_ints(const std::string &v, int *out, int n, int lo, int hi)
{
    const char *c = v.c_str();
    for (int i = 0; i < n && *c; i++) {
        char *end;
        long x = strtol(c, &end, 10);
        if (end == c) break;
        if (x >= lo && x <= hi) out[i] = (int)x;
        c = *end == ',' ? end + 1 : end;
    }
}
static std::string join_ints(const int *v, int n)
{
    std::string s;
    for (int i = 0; i < n; i++) s += (i ? "," : "") + std::to_string(v[i]);
    return s;
}

static std::string env_or(const char *var, const std::string &fallback)
{
    const char *v = getenv(var);
    return v && *v ? std::string(v) : fallback;
}
std::string home_dir() { return env_or("HOME", "/tmp"); }
std::string config_dir() { return env_or("XDG_CONFIG_HOME", home_dir() + "/.config") + "/neogeo-launcher"; }
std::string data_dir() { return env_or("XDG_DATA_HOME", home_dir() + "/.local/share") + "/neogeo-launcher"; }
std::string cache_dir() { return env_or("XDG_CACHE_HOME", home_dir() + "/.cache") + "/neogeo-launcher"; }
bool file_exists(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }
void make_dirs(const std::string &p)
{
    std::string cur;
    for (size_t i = 0; i < p.size(); i++) {
        cur += p[i];
        if (p[i] == '/' && cur.size() > 1 && cur[cur.size() - 2] != ':') plat_mkdir(cur.c_str());   /* not "C:/" */
    }
    plat_mkdir(p.c_str());
}
std::string file_stem(const std::string &p)
{
    size_t s = p.rfind('/');
    std::string b = s == std::string::npos ? p : p.substr(s + 1);
    size_t d = b.rfind('.');
    return d == std::string::npos ? b : b.substr(0, d);
}

std::string exe_dir() { return plat_exe_dir(); }

/* the shader tree shipped with the launcher (third_party/shaders, installed as share/neogeo-launcher/shaders) */
std::string bundled_shader_dir()
{
    static std::string dir;
    static bool done = false;
    if (done) return dir;
    done = true;
    const std::string e = exe_dir();
    const std::string cands[] = { env_or("NGL_SHADER_ROOT", ""), e + "/shaders", e + "/../share/neogeo-launcher/shaders",
                                  e + "/../../third_party/shaders", e + "/../third_party/shaders" };
    for (auto &c : cands) {
        if (c.empty() || !file_exists(c + "/LICENSES.md")) continue;
        char buf[4096];
        dir = plat_realpath(c.c_str(), buf, sizeof buf) ? buf : c;
        break;
    }
    return dir;
}

/* presets from the bundled tree are stored relative to it ("bundled:sonkun/..."), because its absolute path
   changes between installs and on every start of an AppImage */
static const char BUNDLED[] = "bundled:";
std::string preset_to_setting(const std::string &path)
{
    const std::string b = bundled_shader_dir();
    if (!b.empty() && path.size() > b.size() && path.compare(0, b.size(), b) == 0 && path[b.size()] == '/')
        return BUNDLED + path.substr(b.size() + 1);
    return path;
}
std::string preset_from_setting(const std::string &value)
{
    if (value.compare(0, sizeof BUNDLED - 1, BUNDLED) == 0) {
        const std::string b = bundled_shader_dir();
        return b.empty() ? std::string() : b + "/" + value.substr(sizeof BUNDLED - 1);
    }
    return value;
}

/* reads key=value lines; calls f(key, value) */
template <class F> static void read_kv(const std::string &path, F f)
{
    FILE *fp = fopen(path.c_str(), "r");
    if (!fp) return;
    char line[4096];
    while (fgets(line, sizeof line, fp)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        f(std::string(line), std::string(eq + 1));
    }
    fclose(fp);
}

static bool write_atomic(const std::string &path, const std::string &text)
{
    std::string tmp = path + ".tmp";
    FILE *fp = fopen(tmp.c_str(), "w");
    if (!fp) return false;
    fwrite(text.data(), 1, text.size(), fp);
    fclose(fp);
    return plat_rename(tmp.c_str(), path.c_str()) == 0;
}

static std::string fmt_params(const ShaderParams &p)
{
    std::string out;
    char buf[64];
    for (auto &kv : p) { snprintf(buf, sizeof buf, "%g", kv.second); out += "param." + kv.first + "=" + buf + "\n"; }
    return out;
}

Settings load_settings()
{
    Settings s;
    read_kv(config_dir() + "/launcher.ini", [&](const std::string &k, const std::string &v) {
        int i = atoi(v.c_str());
        if (k == "rom_dir" && !v.empty()) s.rom_dirs.push_back(v);
        else if (k == "scale") s.scale = std::clamp(i, 1, 8);
        else if (k == "fullscreen") s.fullscreen = i != 0;
        else if (k == "text_size") s.text_size = std::clamp(i, 0, 2);
        else if (k == "region") s.region = std::clamp(i, 0, 2);
        else if (k == "mvs") s.mvs = i != 0;
        else if (k == "free_play") s.free_play = i != 0;
        else if (k == "scale_mode") s.scale_mode = std::clamp(i, 0, 1);
        else if (k == "aspect") s.aspect = std::clamp(i, 0, 2);
        else if (k == "smooth") s.smooth = i != 0;
        else if (k == "volume") s.volume = std::clamp(i, 0, 100);
        else if (k == "frame_rate") s.frame_rate = std::clamp(i, 0, 2);
        else if (k == "widescreen") s.widescreen = std::clamp(i, 0, 3);
        else if (k == "deflicker") s.deflicker = i != 0;
        else if (k == "shadow") s.shadow = std::clamp(i, 0, 3);
        else if (k == "side_art") s.side_art = std::clamp(i, 0, 2);
        else if (k == "shader_dir") s.shader_dir = v;
        else if (k == "shader_on") s.shader_on = i != 0;
        else if (k == "shader") s.shader = v;
        else if (k == "p1.keys" || k == "p2.keys") parse_ints(v, s.input.key[k[1] - '1'], NGI_COUNT, 0, SDL_NUM_SCANCODES - 1);
        else if (k == "p1.pad" || k == "p2.pad") parse_ints(v, s.input.pad[k[1] - '1'], NGI_COUNT, -1, NGI_PAD_RT);
        else if (k.rfind("param.", 0) == 0) s.shader_params[k.substr(6)] = (float)atof(v.c_str());
    });
    return s;
}

void save_settings(const Settings &s)
{
    make_dirs(config_dir());
    std::string t = "# Neo Geo Launcher settings\n";
    for (auto &d : s.rom_dirs) t += "rom_dir=" + d + "\n";
    char buf[512];
    snprintf(buf, sizeof buf, "scale=%d\nfullscreen=%d\nregion=%d\nscale_mode=%d\naspect=%d\nsmooth=%d\nvolume=%d\nshader_on=%d\ntext_size=%d\n",
             s.scale, s.fullscreen, s.region, s.scale_mode, s.aspect, s.smooth, s.volume, s.shader_on, s.text_size);
    t += buf;
    t += "frame_rate=" + std::to_string(s.frame_rate) + "\n";
    t += "widescreen=" + std::to_string(s.widescreen) + "\n";   /* STUDIO */
    t += "deflicker=" + std::to_string(s.deflicker ? 1 : 0) + "\nshadow=" + std::to_string(s.shadow) + "\n";
    t += "side_art=" + std::to_string(s.side_art) + "\n";
    t += "mvs=" + std::to_string(s.mvs ? 1 : 0) + "\nfree_play=" + std::to_string(s.free_play ? 1 : 0) + "\n";
    for (int p = 0; p < 2; p++) {
        t += "p" + std::to_string(p + 1) + ".keys=" + join_ints(s.input.key[p], NGI_COUNT) + "\n";
        t += "p" + std::to_string(p + 1) + ".pad=" + join_ints(s.input.pad[p], NGI_COUNT) + "\n";
    }
    t += "shader_dir=" + s.shader_dir + "\nshader=" + s.shader + "\n";
    t += fmt_params(s.shader_params);
    write_atomic(config_dir() + "/launcher.ini", t);
}

std::string game_settings_name(const std::string &game_path)
{
    std::string n = file_stem(game_path);
    for (auto &c : n) if (c == '/' || c == '\\') c = '_';
    return n;
}

GameSettings load_game_settings(const std::string &name)
{
    GameSettings gs;
    read_kv(config_dir() + "/games/" + name + ".ini", [&](const std::string &k, const std::string &v) {
        int i = atoi(v.c_str());
        if (k == "region") gs.region = std::clamp(i, -1, 2);
        else if (k == "system") gs.system = std::clamp(i, -1, 1);
        else if (k.rfind("dip", 0) == 0 && k.size() > 3) { int n = atoi(k.c_str() + 3); if (n >= 0 && n < 10) gs.dip[n] = i; }
        else if (k.rfind("count", 0) == 0 && k.size() > 5) { int n = atoi(k.c_str() + 5); if (n >= 0 && n < 2) gs.count[n] = i; }
        else if (k == "shader_mode") gs.shader_mode = std::clamp(i, 0, 2);
        else if (k == "shader") gs.shader = v;
        else if (k == "favourite") gs.favourite = i != 0;
        else if (k.rfind("param.", 0) == 0) gs.shader_params[k.substr(6)] = (float)atof(v.c_str());
    });
    return gs;
}

void save_game_settings(const std::string &name, const std::string &title, const GameSettings &gs)
{
    make_dirs(config_dir() + "/games");
    std::string t = "# " + title + "\n";
    char buf[64];
    snprintf(buf, sizeof buf, "region=%d\n", gs.region); t += buf;
    if (gs.system >= 0) { snprintf(buf, sizeof buf, "system=%d\n", gs.system); t += buf; }
    for (int i = 0; i < 10; i++) if (gs.dip[i] >= 0) { snprintf(buf, sizeof buf, "dip%d=%d\n", i, gs.dip[i]); t += buf; }
    for (int i = 0; i < 2; i++) if (gs.count[i] >= 0) { snprintf(buf, sizeof buf, "count%d=%d\n", i, gs.count[i]); t += buf; }
    snprintf(buf, sizeof buf, "shader_mode=%d\n", gs.shader_mode); t += buf;
    if (!gs.shader.empty()) t += "shader=" + gs.shader + "\n";
    if (gs.favourite) t += "favourite=1\n";
    t += fmt_params(gs.shader_params);
    write_atomic(config_dir() + "/games/" + name + ".ini", t);
}

PlayStats load_play_stats(const std::string &name)
{
    PlayStats ps;
    read_kv(data_dir() + "/stats/" + name + ".ini", [&](const std::string &k, const std::string &v) {
        long long i = atoll(v.c_str());
        if (k == "seconds") ps.seconds = std::max(0LL, i);
        else if (k == "last_played") ps.last_played = std::max(0LL, i);
    });
    return ps;
}

void save_play_stats(const std::string &name, const PlayStats &ps)
{
    make_dirs(data_dir() + "/stats");
    char buf[96];
    snprintf(buf, sizeof buf, "seconds=%lld\nlast_played=%lld\n", ps.seconds, ps.last_played);
    write_atomic(data_dir() + "/stats/" + name + ".ini", buf);
}

} // namespace ngl
