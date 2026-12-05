/* KOF Studio: editor window (SDL2 renderer + Dear ImGui).
 *
 * Tabs: Game (play, input history), Sprites (live sprite chains, tile browser, tile painter), Palettes (live
 * palette RAM, write back to the P-ROM), Sounds (every driver command: scan, play, label, export), Samples
 * (ADPCM sample table: play, export, replace) and Mod (save/load edits, test them in the launcher).
 *
 * The emulated machine is shared: playing a sound takes it over (the game is parked in a state file) and the
 * Game tab takes it back. */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"
#include "studio.h"
#include "platform.h"
#include "kof98.h"
#include "settings.h"
#include "input.h"
#include <algorithm>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#endif

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_AudioDeviceID adev;
static std::string status_msg;
static std::string set_path;

/* ---------- small helpers --------------------------------------------------------------------------------- */
struct Tex {
    SDL_Texture *t = nullptr; int w = 0, h = 0;
    void upload(const uint32_t *px, int pw, int ph) {
        if (!t || pw != w || ph != h) {
            if (t) SDL_DestroyTexture(t);
            t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, pw, ph);
            SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest);
            w = pw; h = ph;
        }
        SDL_UpdateTexture(t, nullptr, px, pw * 4);
    }
    ImTextureID id() const { return (ImTextureID)(intptr_t)t; }
};

static void set_status(const char *fmt, ...)
{
    char b[512]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    status_msg = b;
}

static std::string file_dialog(bool save, const char *filter, const char *def_name)
{
#ifdef _WIN32
    char buf[1024]; snprintf(buf, sizeof buf, "%s", def_name ? def_name : "");
    for (char *p = buf; *p; p++) if (*p == '/') *p = '\\';
    OPENFILENAMEA o; memset(&o, 0, sizeof o);
    o.lStructSize = sizeof o; o.lpstrFilter = filter; o.lpstrFile = buf; o.nMaxFile = sizeof buf;
    o.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    BOOL ok = save ? GetSaveFileNameA(&o) : GetOpenFileNameA(&o);
    return ok ? std::string(buf) : std::string();
#else
    (void)save; (void)filter;
    return def_name ? def_name : "";    /* no native dialog: use the default path */
#endif
}

static std::string work_path(const char *name)
{
    return std::string(studio_work_dir()) + "/" + name;
}

/* ---------- machine ownership ----------------------------------------------------------------------------- */
enum { OWN_GAME, OWN_SOUND };
static int owner = OWN_GAME;
static bool game_running = false;

static void audio_clear() { if (adev) SDL_ClearQueuedAudio(adev); }

static void machine_to_sound()
{
    if (owner == OWN_SOUND) return;
    studio_save_state(work_path("parked.state").c_str());
    owner = OWN_SOUND;
    game_running = false;
    audio_clear();
}

static void machine_to_game()
{
    if (owner == OWN_GAME) return;
    snd_stop();
    studio_load_state(work_path("parked.state").c_str());
    owner = OWN_GAME;
    audio_clear();
}

/* ---------- Game tab -------------------------------------------------------------------------------------- */
static Tex game_tex;
static int game_scale = 3, game_speed = 1;
static bool game_mute = false, game_keys_active = false;
struct InputRun { uint8_t bits; int frames; };
static std::vector<InputRun> input_hist;

/* the launcher's controls (launcher.ini, CONTROLS pages): keyboard keys, the first two gamepads, combinations */
static ngl::Settings key_cfg;
static bool key_cfg_loaded = false;
static SDL_GameController *pads[2];

static unsigned player_input(int p, const Uint8 *k)
{
    const NglInputMap *m = &key_cfg.input;
    SDL_GameController *c = pads[p];
    unsigned v = 0;
    for (int i = 0; i < NGI_COUNT; i++) {
        int sc = m->key[p][i], b = m->pad[p][i];
        bool on = sc > 0 && sc < SDL_NUM_SCANCODES && k[sc];
        if (c && !on) {
            if (b == NGI_PAD_LT) on = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16000;
            else if (b == NGI_PAD_RT) on = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16000;
            else if (b >= 0 && b < SDL_CONTROLLER_BUTTON_MAX) on = SDL_GameControllerGetButton(c, (SDL_GameControllerButton)b);
        }
        if (on) v |= 1u << i;
    }
    if (c) {
        int ax = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX), ay = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
        if (ay < -16000) v |= 1u << NGI_UP;
        if (ay > 16000) v |= 1u << NGI_DOWN;
        if (ax < -16000) v |= 1u << NGI_LEFT;
        if (ax > 16000) v |= 1u << NGI_RIGHT;
    }
    if (v & 1u << NGI_AB) v |= IN_A | IN_B;
    if (v & 1u << NGI_CD) v |= IN_C | IN_D;
    if (v & 1u << NGI_BC) v |= IN_B | IN_C;
    if (v & 1u << NGI_ABC) v |= IN_A | IN_B | IN_C;
    return v;
}

static uint8_t read_keys(uint8_t *status, uint8_t *p2)
{
    if (!key_cfg_loaded) { key_cfg_loaded = true; key_cfg = ngl::load_settings(); }
    for (int i = 0, n = 0; i < SDL_NumJoysticks() && n < 2; i++)     /* first gamepad P1, second P2 */
        if (SDL_IsGameController(i)) { if (!pads[n]) pads[n] = SDL_GameControllerOpen(i); n++; }
    const Uint8 *k = SDL_GetKeyboardState(nullptr);
    unsigned a = player_input(0, k), b = player_input(1, k);
    *status = (uint8_t)((a & 1u << NGI_START ? ST_P1START : 0) | (a & 1u << NGI_SELECT ? ST_P1SELECT : 0) |
                        (b & 1u << NGI_START ? ST_P2START : 0) | (b & 1u << NGI_SELECT ? ST_P2SELECT : 0));
    *p2 = (uint8_t)b;
    return (uint8_t)a;
}

/* "A S D F, start Return" from the map, for the help line */
static std::string keys_text(int p)
{
    if (!key_cfg_loaded) { key_cfg_loaded = true; key_cfg = ngl::load_settings(); }
    const int *k = key_cfg.input.key[p];
    auto nm = [](int sc) { return std::string(sc > 0 ? SDL_GetScancodeName((SDL_Scancode)sc) : "-"); };
    return nm(k[NGI_UP]) + "/" + nm(k[NGI_DOWN]) + "/" + nm(k[NGI_LEFT]) + "/" + nm(k[NGI_RIGHT]) + ", A-D " +
           nm(k[NGI_A]) + " " + nm(k[NGI_B]) + " " + nm(k[NGI_C]) + " " + nm(k[NGI_D]) + ", start " + nm(k[NGI_START]);
}

/* numpad notation as fighting game players write inputs: 2 down, 6 forward (facing right), 5 neutral */
static const char *numpad(uint8_t b)
{
    int x = (b & IN_LEFT) ? -1 : (b & IN_RIGHT) ? 1 : 0, y = (b & IN_DOWN) ? -1 : (b & IN_UP) ? 1 : 0;
    static const char *n[3][3] = { { "1", "2", "3" }, { "4", "5", "6" }, { "7", "8", "9" } };
    return n[y + 1][x + 1];
}

static void game_step(bool keys)
{
    uint8_t st = 0, p2 = 0, p1 = keys ? read_keys(&st, &p2) : 0;
    studio_script_input(&p1, &p2, &st);
    studio_frame(p1, p2, st);
    if (input_hist.empty() || input_hist.back().bits != p1) input_hist.push_back({ p1, 1 });
    else input_hist.back().frames++;
    if (input_hist.size() > 200) input_hist.erase(input_hist.begin());
    int16_t buf[4096 * 2]; int got;
    while ((got = sound_fetch(buf, 4096)) > 0)
        if (adev && !game_mute && SDL_GetQueuedAudioSize(adev) < 44100 * 4 / 4) SDL_QueueAudio(adev, buf, (Uint32)got * 4);
}

/* reload the set at another width; unsaved edits go through a temporary mod */
static void reopen_width(int w)
{
    char msg[256];
    std::string tmp = work_path("reload.kofmod");
    bool kept = mod_save(tmp.c_str(), msg, sizeof msg);
    studio_set_width(w);
    if (!studio_open(set_path.c_str())) { set_status("%s", studio_error()); return; }
    if (kept) mod_apply_file(tmp.c_str(), msg, sizeof msg);
    owner = OWN_GAME; game_running = false; input_hist.clear(); audio_clear();
    set_status(studio_screen_width() > SCREEN_W ? "widescreen %d pixels (the game restarted)" : "4:3 (the game restarted)", studio_screen_width());
}

static void tab_game()
{
    if (owner != OWN_GAME) {
        ImGui::TextWrapped("The machine is playing sounds. Return to the game where you left it:");
        if (ImGui::Button("Back to the game")) machine_to_game();
        return;
    }
    if (ImGui::Button(game_running ? "Pause" : "Run")) { game_running = !game_running; audio_clear(); }
    ImGui::SameLine(); if (ImGui::Button("Step")) { game_running = false; game_step(true); }
    ImGui::SameLine(); if (ImGui::Button("Reset")) { studio_reset(); input_hist.clear(); audio_clear(); }
    ImGui::SameLine(); if (ImGui::Button("Save state")) set_status(studio_save_state(work_path("quick.state").c_str()) ? "state saved" : "could not save the state");
    ImGui::SameLine(); if (ImGui::Button("Load state")) { set_status(studio_load_state(work_path("quick.state").c_str()) ? "state loaded" : "no saved state"); audio_clear(); }
    ImGui::SameLine(); ImGui::SetNextItemWidth(90); ImGui::SliderInt("speed", &game_speed, 1, 8, "x%d");
    ImGui::SameLine(); ImGui::SetNextItemWidth(90); ImGui::SliderInt("zoom", &game_scale, 1, 4, "%dx");
    ImGui::SameLine(); ImGui::Checkbox("mute", &game_mute);

    ImGui::SameLine();
    bool wide = studio_screen_width() > SCREEN_W;
    if (ImGui::Checkbox("widescreen", &wide)) reopen_width(wide ? widescreen_width_setting(2) : SCREEN_W);
    ImGui::SameLine();
    bool defl = ngl_deflicker != 0;
    if (ImGui::Checkbox("transparency", &defl)) ngl_deflicker = defl;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("shadows and effects the game blinks every other frame are shown half transparent");
    if (wide) {
        ImGui::SameLine();
        if (ImGui::Button("Margin art template")) {   /* the mirrored backgrounds on screen -> bg_<tile>.png */
            std::string dir = work_path("art");
            plat_mkdir(dir.c_str());
            char msg[2048];
            int n = studio_art_templates(dir.c_str(), msg, sizeof msg);
            set_status(n ? "template(s) written: %s - paint the margins, keep the 16 colours, copy to assets/kof98" : "%s", msg);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("pause on a menu or win screen whose sides are mirrored, then export its background\nto paint your own margins (indexed PNG, the game's picture at X 80-399)");
    }
    int sw = studio_screen_width();
    int hw, hh;                  /* an HD picture on the screen (hd.c): show the composed, larger frame */
    const uint32_t *hdf = hd_compose(studio_framebuffer(), sw, SCREEN_H, &hw, &hh);
    if (hdf) game_tex.upload(hdf, hw, hh); else game_tex.upload(studio_framebuffer(), sw, SCREEN_H);
    ImGui::BeginGroup();
    ImGui::Image(game_tex.id(), ImVec2((float)sw * game_scale, (float)SCREEN_H * game_scale));
    game_keys_active = !ImGui::GetIO().WantTextInput;   /* the Game tab is open and no text is being typed */
    ImGui::TextDisabled("P1: %s   P2: %s   (the launcher's CONTROLS)   frame %llu", keys_text(0).c_str(),
                        keys_text(1).c_str(), (unsigned long long)ng->frame);
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginChild("inputs", ImVec2(230, (float)SCREEN_H * game_scale), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("P1 input history");
    if (ImGui::SmallButton("clear")) input_hist.clear();
    ImGui::Separator();
    for (int i = (int)input_hist.size() - 1, shown = 0; i >= 0 && shown < 40; i--, shown++) {
        const InputRun &r = input_hist[i];
        char btn[8] = ""; int n = 0;
        if (r.bits & IN_A) btn[n++] = 'A';
        if (r.bits & IN_B) btn[n++] = 'B';
        if (r.bits & IN_C) btn[n++] = 'C';
        if (r.bits & IN_D) btn[n++] = 'D';
        btn[n] = 0;
        ImGui::Text("%4d  %s %s", std::min(r.frames, 9999), numpad(r.bits), btn);
    }
    ImGui::EndChild();
}

/* ---------- Sprites tab ----------------------------------------------------------------------------------- */
struct Chain { int first, cols, rows, x, y, pal; uint32_t tile; };
static std::vector<Chain> chains;
static int sel_chain = -1;
static Tex chain_tex, sheet_tex, edit_tex;
static uint32_t sheet_first = 0, edit_tile = 0;
static int sheet_pal = 0, edit_pal = 0, paint_color = 1, chain_zoom = 2;
static bool sheet_grey = false;

static void scan_chains()
{
    chains.clear();
    for (int n = 1; n < 381; n++) {
        uint16_t scb3 = ng->vram[0x8200 + n], scb4 = ng->vram[0x8400 + n];
        if (scb3 & 0x40) { if (!chains.empty() && chains.back().first + chains.back().cols == n) chains.back().cols++; continue; }
        int rows = scb3 & 0x3F;
        if (!rows) continue;
        Chain c;
        c.first = n; c.cols = 1; c.rows = rows > 32 ? 32 : rows;
        c.x = scb4 >> 7; c.y = (0x200 - (scb3 >> 7)) & 0x1FF;
        uint16_t attr = ng->vram[n * 64 + 1];
        c.tile = ng->vram[n * 64] | (uint32_t)(attr & 0xF0) << 12;
        c.pal = attr >> 8;
        chains.push_back(c);
    }
    /* drop chains of nothing but tile 0; name each by its first non-empty tile */
    std::vector<Chain> keep;
    int best = -1, best_area = 0;
    for (Chain c : chains) {
        bool any = false;
        for (int col = 0; col < c.cols && !any; col++)
            for (int r = 0; r < c.rows && !any; r++) {
                int n = c.first + col;
                uint16_t lo = ng->vram[n * 64 + r * 2], at = ng->vram[n * 64 + r * 2 + 1];
                if (lo || (at & 0xF0)) { any = true; c.tile = lo | (uint32_t)(at & 0xF0) << 12; c.pal = at >> 8; }
            }
        if (!any) continue;
        if (c.cols * c.rows > best_area && c.rows <= 16) { best_area = c.cols * c.rows; best = (int)keep.size(); }
        keep.push_back(c);
    }
    chains.swap(keep);
    if (sel_chain < 0 || sel_chain >= (int)chains.size()) sel_chain = best;
}

/* draws one sprite chain as the game assembled it (no zoom), each tile with its own palette and flips */
static void render_chain(const Chain &c, std::vector<uint32_t> &img, int &w, int &h)
{
    w = c.cols * 16; h = c.rows * 16;
    img.assign((size_t)w * h, 0);
    const uint16_t *pal = ng->pal[ng->pal_bank];
    uint8_t px[256];
    for (int col = 0; col < c.cols; col++)
        for (int r = 0; r < c.rows; r++) {
            int n = c.first + col;
            uint16_t lo = ng->vram[n * 64 + r * 2], attr = ng->vram[n * 64 + r * 2 + 1];
            uint32_t tile = lo | (uint32_t)(attr & 0xF0) << 12;
            tile_decode(tile, px);
            int pb = (attr >> 8) << 4;
            for (int y = 0; y < 16; y++)
                for (int x = 0; x < 16; x++) {
                    int sx = (attr & 1) ? 15 - x : x, sy = (attr & 2) ? 15 - y : y;
                    int ci = px[sy * 16 + sx];
                    if (ci) img[(size_t)(r * 16 + y) * w + col * 16 + x] = color_argb(pal[pb | ci]);
                }
        }
}

static uint32_t pal_color(int pal, int ci, bool grey)
{
    if (grey) { uint32_t v = (uint32_t)ci * 17; return 0xFF000000u | v << 16 | v << 8 | v; }
    return color_argb(ng->pal[ng->pal_bank][(pal & 0xFF) * 16 + ci]);
}

static void tile_editor()
{
    ImGui::Text("Tile %05X  palette %02X", edit_tile, edit_pal);
    uint32_t ts = edit_tile * TILE_BYTES;
    const uint8_t *orig_c = studio_region_orig(REG_C);
    bool changed = orig_c && memcmp(ng->crom + ts, orig_c + ts, TILE_BYTES);
    if (changed) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1, .7f, .2f, 1), "edited"); }
    uint8_t px[256];
    tile_decode(edit_tile, px);
    const float cell = 18;
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int ci = px[y * 16 + x];
            ImVec2 a(o.x + x * cell, o.y + y * cell), b(a.x + cell - 1, a.y + cell - 1);
            uint32_t c = ci ? pal_color(edit_pal, ci, false) : ((x + y) & 1 ? 0xFF303030u : 0xFF404040u);
            dl->AddRectFilled(a, b, IM_COL32(c >> 16 & 255, c >> 8 & 255, c & 255, 255));
        }
    ImGui::InvisibleButton("##paint", ImVec2(cell * 16, cell * 16));
    if (ImGui::IsItemHovered()) {
        ImVec2 m = ImGui::GetIO().MousePos;
        int x = (int)((m.x - o.x) / cell), y = (int)((m.y - o.y) / cell);
        if (x >= 0 && x < 16 && y >= 0 && y < 16) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && px[y * 16 + x] != paint_color) {
                px[y * 16 + x] = (uint8_t)paint_color; tile_encode(edit_tile, px);
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) paint_color = px[y * 16 + x];
        }
    }
    ImGui::TextUnformatted("Colour (left click paints, right click picks):");
    for (int ci = 0; ci < 16; ci++) {
        uint32_t c = pal_color(edit_pal, ci, false);
        ImVec4 col(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, ci ? 1.f : .25f);
        if (ci) ImGui::SameLine(0, 2);
        ImGui::PushID(ci);
        if (ImGui::ColorButton("##c", col, ImGuiColorEditFlags_NoTooltip, ImVec2(18, 18))) paint_color = ci;
        if (ci == paint_color) ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), IM_COL32(255, 255, 0, 255), 0.0f, 0, 2.0f);
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(120);
    ImGui::InputScalar("tile", ImGuiDataType_U32, &edit_tile, nullptr, nullptr, "%05X", ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine(); ImGui::SetNextItemWidth(100); ImGui::InputInt("palette", &edit_pal); edit_pal &= 0xFF;
    if (ImGui::Button("Revert tile")) mod_revert(REG_C, ts, TILE_BYTES);
    ImGui::SameLine(); if (ImGui::Button("Flip H")) { uint8_t q[256]; for (int i = 0; i < 256; i++) q[i] = px[(i & ~15) | (15 - (i & 15))]; tile_encode(edit_tile, q); }
    ImGui::SameLine(); if (ImGui::Button("Clear")) { uint8_t q[256] = { 0 }; tile_encode(edit_tile, q); }
    if (edit_tile >= studio_tile_count()) edit_tile = studio_tile_count() - 1;
}

static void tab_sprites()
{
    if (ImGui::BeginTabBar("spr")) {
        if (ImGui::BeginTabItem("Live sprites")) {
            if (owner != OWN_GAME) ImGui::TextDisabled("(showing the parked game's last picture: switch to the Game tab to update)");
            if (ImGui::Button("Capture from the game screen") || chains.empty()) scan_chains();
            ImGui::SameLine(); ImGui::TextDisabled("pause the game on a frame, then capture: each chain is one object the game drew");
            ImGui::BeginChild("chains", ImVec2(330, 0), ImGuiChildFlags_Borders);
            if (ImGui::BeginTable("ct", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn("spr"); ImGui::TableSetupColumn("x,y"); ImGui::TableSetupColumn("size");
                ImGui::TableSetupColumn("tile"); ImGui::TableSetupColumn("pal"); ImGui::TableSetupColumn("");
                ImGui::TableHeadersRow();
                for (int i = 0; i < (int)chains.size(); i++) {
                    const Chain &c = chains[i];
                    ImGui::TableNextRow(); ImGui::TableNextColumn();
                    char id[16]; snprintf(id, sizeof id, "%d", c.first);
                    if (ImGui::Selectable(id, sel_chain == i, ImGuiSelectableFlags_SpanAllColumns)) sel_chain = i;
                    ImGui::TableNextColumn(); ImGui::Text("%d,%d", c.x, c.y);
                    ImGui::TableNextColumn(); ImGui::Text("%dx%d", c.cols, c.rows);
                    ImGui::TableNextColumn(); ImGui::Text("%05X", c.tile);
                    ImGui::TableNextColumn(); ImGui::Text("%02X", c.pal);
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginChild("chainview", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
            if (sel_chain >= 0 && sel_chain < (int)chains.size()) {
                const Chain &c = chains[sel_chain];
                std::vector<uint32_t> img; int w, h;
                render_chain(c, img, w, h);
                chain_tex.upload(img.data(), w, h);
                ImGui::SetNextItemWidth(100); ImGui::SliderInt("zoom", &chain_zoom, 1, 6, "%dx");
                ImGui::SameLine();
                if (ImGui::Button("Export PNG")) {
                    char def[64]; snprintf(def, sizeof def, "sprite_%d.png", c.first);
                    std::string p = file_dialog(true, "PNG image\0*.png\0", work_path(def).c_str());
                    if (!p.empty()) set_status(png_write(p.c_str(), img.data(), w, h) ? "saved %s" : "could not save %s", p.c_str());
                }
                ImGui::SameLine(); ImGui::TextDisabled("click a tile to edit it");
                ImVec2 o = ImGui::GetCursorScreenPos();
                ImGui::Image(chain_tex.id(), ImVec2((float)w * chain_zoom, (float)h * chain_zoom));
                if (ImGui::IsItemClicked()) {
                    ImVec2 m = ImGui::GetIO().MousePos;
                    int col = (int)((m.x - o.x) / (16 * chain_zoom)), r = (int)((m.y - o.y) / (16 * chain_zoom));
                    if (col >= 0 && col < c.cols && r >= 0 && r < c.rows) {
                        int n = c.first + col;
                        uint16_t attr = ng->vram[n * 64 + r * 2 + 1];
                        edit_tile = ng->vram[n * 64 + r * 2] | (uint32_t)(attr & 0xF0) << 12;
                        edit_pal = attr >> 8;
                        sheet_first = edit_tile & ~0xFFu; sheet_pal = edit_pal;
                        ImGui::OpenPopup("tileedit");
                    }
                }
                if (ImGui::BeginPopup("tileedit")) { tile_editor(); ImGui::EndPopup(); }
            } else ImGui::TextDisabled("select a chain on the left");
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Tile browser")) {
            uint32_t total = studio_tile_count();
            ImGui::SetNextItemWidth(120);
            ImGui::InputScalar("first tile", ImGuiDataType_U32, &sheet_first, nullptr, nullptr, "%05X", ImGuiInputTextFlags_CharsHexadecimal);
            ImGui::SameLine(); if (ImGui::Button("<<")) sheet_first = sheet_first >= 0x1000 ? sheet_first - 0x1000 : 0;
            ImGui::SameLine(); if (ImGui::Button("<")) sheet_first = sheet_first >= 256 ? sheet_first - 256 : 0;
            ImGui::SameLine(); if (ImGui::Button(">")) sheet_first += 256;
            ImGui::SameLine(); if (ImGui::Button(">>")) sheet_first += 0x1000;
            ImGui::SameLine(); ImGui::SetNextItemWidth(100); ImGui::InputInt("palette", &sheet_pal); sheet_pal &= 0xFF;
            ImGui::SameLine(); ImGui::Checkbox("grey", &sheet_grey);
            ImGui::SameLine(); ImGui::TextDisabled("of %05X tiles", total);
            if (sheet_first + 256 > total) sheet_first = total - 256;
            sheet_first &= ~0xFu;
            std::vector<uint32_t> img(256 * 256);
            uint8_t px[256];
            for (int t = 0; t < 256; t++) {
                tile_decode(sheet_first + t, px);
                int ox = (t % 16) * 16, oy = (t / 16) * 16;
                for (int i = 0; i < 256; i++)
                    img[(size_t)(oy + i / 16) * 256 + ox + i % 16] = px[i] ? pal_color(sheet_pal, px[i], sheet_grey) : 0xFF202830u;
            }
            sheet_tex.upload(img.data(), 256, 256);
            ImVec2 o = ImGui::GetCursorScreenPos();
            ImGui::Image(sheet_tex.id(), ImVec2(256 * 2.5f, 256 * 2.5f));
            if (ImGui::IsItemHovered()) {
                ImVec2 m = ImGui::GetIO().MousePos;
                int t = (int)((m.y - o.y) / 40) * 16 + (int)((m.x - o.x) / 40);
                if (t >= 0 && t < 256) {
                    ImGui::SetTooltip("tile %05X", sheet_first + t);
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { edit_tile = sheet_first + t; edit_pal = sheet_pal; }
                }
            }
            ImGui::SameLine();
            ImGui::BeginGroup(); tile_editor(); ImGui::EndGroup();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

/* ---------- Palettes tab ---------------------------------------------------------------------------------- */
static int sel_pal = 0;
static std::vector<uint32_t> pal_hits;

static void tab_palettes()
{
    uint16_t *pal = ng->pal[ng->pal_bank];
    ImGui::TextDisabled("Palette RAM as the game set it (bank %d). Edits show at once; \"Write to P-ROM\" makes them part of the mod.", ng->pal_bank);
    ImGui::BeginChild("pals", ImVec2(16 * 15 + 70, 0), ImGuiChildFlags_Borders);
    for (int p = 0; p < 256; p++) {
        ImGui::PushID(p);
        char l[8]; snprintf(l, sizeof l, "%02X", p);
        if (ImGui::Selectable(l, sel_pal == p, 0, ImVec2(24, 12))) { sel_pal = p; pal_hits.clear(); }
        for (int i = 0; i < 16; i++) {
            ImGui::SameLine(0, 1);
            uint32_t c = color_argb(pal[p * 16 + i]);
            ImGui::PushID(i);
            ImGui::ColorButton("##c", ImVec4(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, 1),
                               ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(14, 12));
            if (ImGui::IsItemClicked()) { sel_pal = p; pal_hits.clear(); }
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::Text("Palette %02X", sel_pal);
    for (int i = 0; i < 16; i++) {
        uint16_t &w = pal[sel_pal * 16 + i];
        uint32_t c = color_argb(w);
        float col[3] = { ((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f };
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(220);
        char l[16]; snprintf(l, sizeof l, "%2d  %04X", i, w);
        if (ImGui::ColorEdit3(l, col, ImGuiColorEditFlags_DisplayRGB))
            w = color_from_rgb((uint8_t)(col[0] * 255 + .5f), (uint8_t)(col[1] * 255 + .5f), (uint8_t)(col[2] * 255 + .5f));
        ImGui::PopID();
    }
    if (ImGui::Button("Find in P-ROM")) {      /* the game copies palettes from the program ROM */
        pal_hits.clear();
        const uint8_t *o = studio_region_orig(REG_P);
        uint32_t n; studio_region(REG_P, &n);
        /* search the unedited ROM for colours 1..15 of the palette as it is in RAM now */
        uint8_t want[30];
        for (int i = 1; i < 16; i++) wr16(want + (i - 1) * 2, pal[sel_pal * 16 + i]);
        for (uint32_t a = 2; a + 30 <= n; a += 2) if (!memcmp(o + a, want, 30)) pal_hits.push_back(a - 2);
        set_status(pal_hits.empty() ? "not found in the P-ROM: this palette is built at run time (or already edited)" : "%zu place(s) in the P-ROM", pal_hits.size());
    }
    for (size_t k = 0; k < pal_hits.size() && k < 8; k++) {
        ImGui::PushID((int)k);
        ImGui::Text("P-ROM %06X", pal_hits[k]);
        ImGui::SameLine();
        if (ImGui::SmallButton("Write to P-ROM")) {
            uint32_t n; uint8_t *p = studio_region(REG_P, &n);
            for (int i = 0; i < 16; i++) wr16(p + pal_hits[k] + i * 2, pal[sel_pal * 16 + i]);
            /* the first MB of the P-ROM is also the 68000's view at $000000 */
            if (pal_hits[k] + 32 <= 0x100000) memcpy(ng->ram + pal_hits[k], p + pal_hits[k], 32);
            set_status("palette written to P-ROM %06X (part of the mod)", pal_hits[k]);
        }
        ImGui::PopID();
    }
    ImGui::EndGroup();
}

/* ---------- Sounds tab ------------------------------------------------------------------------------------ */
static int sel_code = -1, snd_filter = 0, scan_next = -1;
static float scan_seconds = 10, export_seconds = 60;
static bool snd_playing = false;
static const char *kind_names[] = { "?", "silent", "sfx", "music", "system" };

static void play_code(int code)
{
    machine_to_sound();
    audio_clear();
    snd_play(code);
    snd_playing = true;
}

static void stop_sound()
{
    audio_clear();
    if (owner == OWN_SOUND) snd_stop();
    snd_playing = false;
}

static void feed_sound_audio()
{
    if (!snd_playing || owner != OWN_SOUND || !adev) return;
    int16_t buf[2048 * 2];
    while (SDL_GetQueuedAudioSize(adev) < 44100 * 4 / 6) {
        int n = snd_render(buf, 2048);
        SDL_QueueAudio(adev, buf, (Uint32)n * 4);
    }
}

static void tab_sounds()
{
    static bool loaded = false;
    if (!loaded) { loaded = true; snd_load_index(); }
    if (scan_next >= 0) {
        ImGui::ProgressBar(scan_next / 256.f, ImVec2(300, 0), "scanning...");
        for (int k = 0; k < 3 && scan_next < 256; k++) snd_scan_code(scan_next++, scan_seconds);
        if (scan_next >= 256) { snd_scan_end(); scan_next = -1; set_status("scan done: %d samples found", snd_sample_count()); }
        return;
    }
    if (ImGui::Button("Scan all 256 sound codes")) {
        stop_sound(); machine_to_sound();
        if (snd_scan_begin()) scan_next = 0; else set_status("could not prepare the sound driver");
    }
    ImGui::SameLine(); ImGui::SetNextItemWidth(120); ImGui::SliderFloat("seconds per code", &scan_seconds, 4, 30, "%.0f s");
    ImGui::SameLine(); ImGui::TextDisabled("(a sound still playing at the end counts as music)");
    ImGui::RadioButton("all", &snd_filter, 0); ImGui::SameLine();
    ImGui::RadioButton("music", &snd_filter, SND_MUSIC); ImGui::SameLine();
    ImGui::RadioButton("sfx", &snd_filter, SND_SFX); ImGui::SameLine();
    ImGui::RadioButton("silent", &snd_filter, SND_SILENT);
    ImGui::SameLine(); if (ImGui::Button("Stop")) stop_sound();

    ImGui::BeginChild("codes", ImVec2(520, 0), ImGuiChildFlags_Borders);
    if (ImGui::BeginTable("st", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("code"); ImGui::TableSetupColumn("kind"); ImGui::TableSetupColumn("length");
        ImGui::TableSetupColumn("peak"); ImGui::TableSetupColumn("samples"); ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (int c = 0; c < 256; c++) {
            SoundInfo *s = snd_info(c);
            if (snd_filter && s->kind != snd_filter) continue;
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            char id[8]; snprintf(id, sizeof id, "%02X", c);
            if (ImGui::Selectable(id, sel_code == c, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                sel_code = c;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) play_code(c);
            }
            ImGui::TableNextColumn(); ImGui::TextUnformatted(kind_names[s->kind >= 0 && s->kind <= 4 ? s->kind : 0]);
            ImGui::TableNextColumn(); if (s->kind == SND_MUSIC) ImGui::TextUnformatted("loops"); else ImGui::Text("%.2f s", s->seconds);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", s->peak);
            ImGui::TableNextColumn(); ImGui::Text("%d", s->nsamples);
            ImGui::TableNextColumn();
            if (music_has(c)) { ImGui::TextColored(ImVec4(.4f, 1, .5f, 1), "MP3"); ImGui::SameLine(); }
            ImGui::TextUnformatted(s->label);
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (sel_code >= 0) {
        SoundInfo *s = snd_info(sel_code);
        ImGui::Text("Sound code %02X  (%s)", sel_code, kind_names[s->kind >= 0 && s->kind <= 4 ? s->kind : 0]);
        if (ImGui::Button("Play")) play_code(sel_code);
        ImGui::SameLine(); if (ImGui::Button("Stop##1")) stop_sound();
        ImGui::SetNextItemWidth(260);
        if (ImGui::InputText("label", s->label, sizeof s->label, ImGuiInputTextFlags_EnterReturnsTrue)) snd_save_index();
        if (ImGui::IsItemDeactivatedAfterEdit()) snd_save_index();
        ImGui::SetNextItemWidth(120); ImGui::SliderFloat("export length", &export_seconds, 1, 300, "%.0f s");
        if (ImGui::Button("Export WAV")) {
            char def[64]; snprintf(def, sizeof def, "sound_%02X.wav", sel_code);
            std::string p = file_dialog(true, "WAV audio\0*.wav\0", work_path(def).c_str());
            if (!p.empty()) {
                stop_sound(); machine_to_sound();
                set_status(snd_export_wav(sel_code, export_seconds, p.c_str()) ? "saved %s" : "could not save %s", p.c_str());
            }
        }
        ImGui::Separator();
        /* MP3 replacement (music.c): <exe>/music/<game>/<code>.mp3, used by the launcher too */
        char mp3[1300];
        snprintf(mp3, sizeof mp3, "%s/%02X.mp3", music_folder(), sel_code);
        if (music_has(sel_code)) {
            ImGui::TextColored(ImVec4(.4f, 1, .5f, 1), "Replaced by an MP3 (plays here and in the launcher)");
            if (ImGui::Button("Remove MP3")) { stop_sound(); remove(mp3); music_rescan(); set_status("the original track is back"); }
        } else if (ImGui::Button("Replace with MP3...")) {
            std::string src = file_dialog(false, "MP3 audio\0*.mp3\0", "");
            if (!src.empty()) {
                std::string dir = music_folder();          /* <exe>/music/<game> */
                plat_mkdir(dir.substr(0, dir.find_last_of('/')).c_str());
                plat_mkdir(dir.c_str());
                FILE *in = fopen(src.c_str(), "rb"), *out = in ? fopen(mp3, "wb") : nullptr;
                bool ok = in && out;
                if (ok) { char b[65536]; size_t n; while ((n = fread(b, 1, sizeof b, in)) > 0) ok &= fwrite(b, 1, n, out) == n; }
                if (in) fclose(in);
                if (out) fclose(out);
                stop_sound(); music_rescan();
                set_status(ok ? "code %02X now plays %s (looping)" : "could not copy %s", sel_code, src.c_str());
            }
        }
        if (s->kind != SND_MUSIC) { ImGui::SameLine(); ImGui::TextDisabled("(meant for music codes)"); }
        ImGui::Separator();
        ImGui::TextUnformatted("Samples this code starts (Samples tab):");
        for (int k = 0; k < s->nsamples; k++) {
            SampleRef *r = snd_sample(s->samples[k]);
            if (!r) continue;
            ImGui::BulletText("#%d  %s  %06X  %.2f s", s->samples[k], r->type ? "B" : "A", r->start,
                              (r->end - r->start) * 2.0 / ADPCMA_RATE);
        }
    } else ImGui::TextDisabled("Select a code; double-click plays it.");
    ImGui::EndGroup();
}

/* ---------- Samples tab ----------------------------------------------------------------------------------- */
static int sel_sample = -1;
static std::vector<float> wave;

static void play_pcm(const int16_t *pcm, size_t n, int rate)
{
    stop_sound();
    if (!adev) return;
    size_t out_n = (size_t)((double)n * 44100 / rate);
    std::vector<int16_t> st(out_n * 2);
    for (size_t i = 0; i < out_n; i++) { int16_t v = pcm[std::min(n - 1, (size_t)((double)i * rate / 44100))]; st[i * 2] = st[i * 2 + 1] = v; }
    SDL_QueueAudio(adev, st.data(), (Uint32)(st.size() * 2));
}

static void load_wave(int idx)
{
    wave.clear();
    size_t n; int rate;
    int16_t *pcm = snd_sample_pcm(idx, &n, &rate);
    if (!pcm) return;
    const size_t pts = 600;
    for (size_t k = 0; k < pts && n; k++) {
        size_t a = k * n / pts, b = std::max(a + 1, (k + 1) * n / pts);
        int pk = 0; for (size_t i = a; i < b && i < n; i++) pk = std::max(pk, abs(pcm[i]));
        wave.push_back(pk / 32768.f);
    }
    free(pcm);
}

static void tab_samples()
{
    if (!snd_sample_count()) { ImGui::TextWrapped("No sample table yet. Scan the sound codes on the Sounds tab first: the scan records every sample the driver plays."); return; }
    ImGui::BeginChild("smp", ImVec2(470, 0), ImGuiChildFlags_Borders);
    if (ImGui::BeginTable("sm", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("#"); ImGui::TableSetupColumn("type"); ImGui::TableSetupColumn("V-ROM");
        ImGui::TableSetupColumn("length"); ImGui::TableSetupColumn("used by", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        const uint8_t *ov = studio_region_orig(REG_V);
        for (int i = 0; i < snd_sample_count(); i++) {
            SampleRef *r = snd_sample(i);
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            char id[16]; snprintf(id, sizeof id, "%d", i);
            if (ImGui::Selectable(id, sel_sample == i, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick)) {
                sel_sample = i; load_wave(i);
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) { size_t n; int rate; int16_t *p = snd_sample_pcm(i, &n, &rate); if (p) { play_pcm(p, n, rate); free(p); } }
            }
            ImGui::TableNextColumn();
            bool edited = r->end <= ng->vroma_size && ov && memcmp(ng->vroma + r->start, ov + r->start, r->end - r->start);
            ImGui::Text("%s%s", r->type ? "B" : "A", edited ? " *" : "");
            ImGui::TableNextColumn(); ImGui::Text("%06X", r->start);
            ImGui::TableNextColumn(); ImGui::Text("%.2f s", (r->end - r->start) * 2.0 / ADPCMA_RATE);
            ImGui::TableNextColumn();
            std::string used;
            for (int c = 0; c < 256 && used.size() < 40; c++) {
                SoundInfo *s = snd_info(c);
                for (int k = 0; k < s->nsamples; k++) if (s->samples[k] == i) { char b[8]; snprintf(b, sizeof b, "%02X ", c); used += b; break; }
            }
            ImGui::TextUnformatted(used.c_str());
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (sel_sample >= 0) {
        SampleRef *r = snd_sample(sel_sample);
        ImGui::Text("Sample #%d: ADPCM-%s, V-ROM %06X-%06X (%u bytes)", sel_sample, r->type ? "B" : "A", r->start, r->end - 1, r->end - r->start);
        if (!wave.empty()) ImGui::PlotHistogram("##w", wave.data(), (int)wave.size(), 0, nullptr, 0, 1, ImVec2(600, 120));
        if (ImGui::Button("Play")) { size_t n; int rate; int16_t *p = snd_sample_pcm(sel_sample, &n, &rate); if (p) { play_pcm(p, n, rate); free(p); } }
        ImGui::SameLine();
        if (ImGui::Button("Export WAV")) {
            char def[64]; snprintf(def, sizeof def, "sample_%03d.wav", sel_sample);
            std::string p = file_dialog(true, "WAV audio\0*.wav\0", work_path(def).c_str());
            size_t n; int rate; int16_t *pcm = p.empty() ? nullptr : snd_sample_pcm(sel_sample, &n, &rate);
            if (pcm) { set_status(wav_write(p.c_str(), pcm, n, 1, rate) ? "saved %s" : "could not save %s", p.c_str()); free(pcm); }
        }
        ImGui::SameLine();
        if (ImGui::Button("Replace from WAV...")) {
            std::string p = file_dialog(false, "WAV audio\0*.wav\0", "");
            char err[256] = "";
            if (!p.empty()) {
                if (snd_sample_replace(sel_sample, p.c_str(), err, sizeof err)) { load_wave(sel_sample); set_status("replaced. %s", err); }
                else set_status("%s", err);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert")) { mod_revert(REG_V, r->start, r->end - r->start); load_wave(sel_sample); }
        ImGui::TextDisabled("A replacement is cut or padded to the slot's length; it plays at %d Hz.", ADPCMA_RATE);
        ImGui::TextDisabled("Play the codes that use it (Sounds tab) to hear it in context.");
    } else ImGui::TextDisabled("Select a sample; double-click plays it.");
    ImGui::EndGroup();
}

/* ---------- Mod tab --------------------------------------------------------------------------------------- */
static size_t changed[REG_COUNT];
static bool changed_valid = false;

static void tab_mod()
{
    ImGui::TextWrapped("Edits live in memory until saved. A mod file holds only the bytes you changed; the launcher applies it on top of your own %s set with --mod.", studio_set_name());
    if (ImGui::Button("Count changes") || !changed_valid) {
        for (int r = 0; r < REG_COUNT; r++) changed[r] = mod_changed_bytes(r);
        changed_valid = true;
    }
    for (int r = 0; r < REG_COUNT; r++) ImGui::BulletText("%-20s %zu bytes changed", studio_region_name(r), changed[r]);
    std::string def = work_path("my-mod.kofmod");
    if (ImGui::Button("Save mod...")) {
        std::string p = file_dialog(true, "KOF Studio mod\0*.kofmod\0", def.c_str());
        char msg[256];
        if (!p.empty()) { bool ok = mod_save(p.c_str(), msg, sizeof msg); set_status("%s: %s", ok ? "saved" : "failed", msg); }
    }
    ImGui::SameLine();
    if (ImGui::Button("Load mod...")) {
        std::string p = file_dialog(false, "KOF Studio mod\0*.kofmod\0", "");
        char msg[256];
        if (!p.empty()) { mod_apply_file(p.c_str(), msg, sizeof msg); set_status("%s", msg); changed_valid = false; }
    }
    ImGui::SameLine();
    if (ImGui::Button("Test in the launcher")) {
        std::string p = work_path("test.kofmod");
        char msg[256];
        if (mod_save(p.c_str(), msg, sizeof msg)) {
            std::string exe = std::string(plat_exe_dir()) + "/neogeo-launcher.exe";
            const char *argv[] = { exe.c_str(), set_path.c_str(), "--mod", p.c_str(), nullptr };
            plat_proc *pr = plat_spawn(argv, nullptr, PLAT_DETACH);
            set_status(pr ? "launcher started with the mod (%s)" : "could not start the launcher: %s", pr ? msg : plat_spawn_error());
            if (pr) plat_free(pr);
        } else set_status("%s", msg);
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert everything")) {
        for (int r = 0; r < REG_COUNT; r++) { uint32_t n; studio_region(r, &n); mod_revert(r, 0, n); }
        if (ng->prom_size) memcpy(ng->ram, ng->prom, ng->prom_size < 0x100000 ? ng->prom_size : 0x100000);
        changed_valid = false; set_status("all edits reverted");
    }
}

#include "gui_chars.inc"

/* ---------- main loop ------------------------------------------------------------------------------------- */
int studio_gui(int argc, char **argv)
{
    const char *set = nullptr, *tab = nullptr, *shot = nullptr;
    int shot_frame = 0, run_frames = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--tab") && i + 1 < argc) tab = argv[++i];
        else if (!strcmp(argv[i], "--gui-shot") && i + 1 < argc) { shot_frame = atoi(argv[++i]); shot = strchr(argv[i], ':'); if (shot) shot++; }
        else if (!strcmp(argv[i], "--run") && i + 1 < argc) run_frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) { if (!studio_script_load(argv[++i])) set_status("cannot open the script %s", argv[i]); }
        else if (!strcmp(argv[i], "--widescreen")) studio_set_width(widescreen_width_setting(2));
        else if (!strcmp(argv[i], "--char") && i + 1 < argc) { unsigned an = 0; sscanf(argv[++i], "%d:%x", &ch_sel, &an); an_sel = (int)an; step_sel = -1; }
        else if (!strcmp(argv[i], "--width") && i + 1 < argc) studio_set_width(atoi(argv[++i]));
        else if (argv[i][0] != '-') set = argv[i];
    }
    if (!set) {
#ifdef _WIN32
        static std::string picked = file_dialog(false, "Neo Geo set (ZIP)\0*.zip\0", "");
        set = picked.empty() ? nullptr : picked.c_str();
#endif
        if (!set) { fprintf(stderr, "usage: kof-studio <set.zip>\n"); return 1; }
    }
    set_path = set;
    if (!studio_open(set)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "KOF Studio", studio_error(), nullptr);
        return 1;
    }
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    char title[256]; snprintf(title, sizeof title, "KOF Studio - %s", studio_set_name());
    win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1500, 940, SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!win || !ren) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_AudioSpec want = {}, have;
    want.freq = 44100; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
    adev = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (adev) SDL_PauseAudioDevice(adev, 0);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui_ImplSDL2_InitForSDLRenderer(win, ren);
    ImGui_ImplSDLRenderer2_Init(ren);

    {   /* the launcher's picture choices that the studio shares */
        ngl::Settings ls = ngl::load_settings();
        ngl_deflicker = ls.deflicker; ngl_shadow_strength = 25 * (ls.shadow + 1);
    }
    for (int f = 0; f < run_frames; f++) game_step(false);   /* scripted start (screenshots) */
    if (run_frames) scan_chains();
    bool running = true;
    int ui_frame = 0;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL2_ProcessEvent(&e);
            if (e.type == SDL_QUIT) running = false;
        }
        bool keys_now = game_keys_active;
        game_keys_active = false;   /* set again by the Game tab while it is shown */
        if (owner == OWN_GAME && game_running)
            for (int k = 0; k < game_speed; k++) game_step(keys_now);
        feed_sound_audio();

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("studio", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::Text("KOF Studio  |  %s  |  %s", studio_set_name(), status_msg.c_str());
        ImGui::BeginChild("tabs", ImVec2(0, 0));
        if (ImGui::BeginTabBar("main")) {
            struct { const char *name; void (*fn)(); } tabs[] = {
                { "Game", tab_game }, { "Characters", tab_characters }, { "Sprites", tab_sprites }, { "Palettes", tab_palettes },
                { "Sounds", tab_sounds }, { "Samples", tab_samples }, { "Mod", tab_mod } };
            for (auto &t : tabs) {
                ImGuiTabItemFlags fl = (tab && ui_frame < 2 && !strcasecmp(tab, t.name)) ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem(t.name, nullptr, fl)) { t.fn(); ImGui::EndTabItem(); }
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
        ImGui::End();
        ImGui::Render();
        SDL_SetRenderDrawColor(ren, 20, 20, 24, 255);
        SDL_RenderClear(ren);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), ren);
        ui_frame++;
        if (shot && ui_frame == shot_frame) {     /* test hook: screenshot of the window, then quit */
            int w, h; SDL_GetRendererOutputSize(ren, &w, &h);
            std::vector<uint32_t> px((size_t)w * h);
            SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_ARGB8888, px.data(), w * 4);
            png_write(shot, px.data(), w, h);
            running = false;
        }
        SDL_RenderPresent(ren);
    }
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
