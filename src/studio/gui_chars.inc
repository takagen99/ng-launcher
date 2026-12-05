/* ---------- Characters tab (KOF98) -------------------------------------------------------------------------
 * Included by gui.cpp. Every character's animations as the game's scripts define them: timing, the graphic of
 * each step, hitboxes, sounds, movement and spawned objects. Edits go straight into the P-ROM (part of the
 * mod) and show in the Game tab at once. */
static bool k98_ready = false, k98_tried = false;
static int ch_sel = 0, an_sel = 0, ch_zoom = 3, step_sel = -1;
static bool ch_flip = false, ch_boxes = true, ch_play = false;
static int play_step = 0, play_left = 0;
static Tex ch_tex;
static char ch_labels[64][32];
static bool ch_labels_loaded = false;

static void ch_labels_io(bool save)
{
    std::string p = work_path("characters.txt");
    if (save) {
        FILE *f = fopen(p.c_str(), "w");
        if (!f) return;
        for (int c = 0; c < k98_char_count() && c < 64; c++) fprintf(f, "%d|%s\n", c, ch_labels[c]);
        fclose(f);
        return;
    }
    ch_labels_loaded = true;
    snprintf(ch_labels[0], sizeof ch_labels[0], "Kyo");   /* the one identified so far; label the rest as you go */
    FILE *f = fopen(p.c_str(), "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        int c; char *bar = strchr(line, '|');
        if (!bar || sscanf(line, "%d", &c) != 1 || c < 0 || c >= 64) continue;
        snprintf(ch_labels[c], sizeof ch_labels[c], "%s", bar + 1);
        ch_labels[c][strcspn(ch_labels[c], "\r\n")] = 0;
    }
    fclose(f);
}

/* one 8-bit P-ROM field as an editable signed or unsigned number */
static bool edit_byte(const char *label, uint32_t rom, bool is_signed, int lo, int hi)
{
    int v = is_signed ? (int8_t)ng->prom[rom] : ng->prom[rom];
    ImGui::SetNextItemWidth(70);
    if (ImGui::InputInt(label, &v, 0, 0)) {
        if (v < lo) v = lo;
        if (v > hi) v = hi;
        ng->prom[rom] = (uint8_t)v;
        return true;
    }
    return false;
}

static bool edit_word(const char *label, uint32_t rom, bool is_signed, bool hex)
{
    int v = is_signed ? (int16_t)rd16(ng->prom + rom) : rd16(ng->prom + rom);
    ImGui::SetNextItemWidth(80);
    bool ch = hex ? ImGui::InputInt(label, &v, 0, 0, ImGuiInputTextFlags_CharsHexadecimal)
                  : ImGui::InputInt(label, &v, 0, 0);
    if (ch) { wr16(ng->prom + rom, (uint16_t)v); return true; }
    return false;
}

static void tab_characters()
{
    if (!k98_tried) { k98_tried = true; k98_ready = k98_open(); }
    if (!k98_ready) { ImGui::TextWrapped("The character data of this set is not recognised (KOF98 only so far)."); return; }
    if (!ch_labels_loaded) ch_labels_io(false);
    int nch = k98_char_count();

    /* the character and animation player 1 shows now (struct at $108100: +$70 character, +$72 animation) */
    if (ImGui::Button("Show player 1's current animation")) {
        ch_sel = rd16(ng->ram + 0x108170) % nch; an_sel = rd16(ng->ram + 0x108172); step_sel = -1; play_step = 0;
    }
    ImGui::SameLine(); ImGui::TextDisabled("pause the Game tab during a move, then click: it jumps to that move here");

    ImGui::BeginChild("chars", ImVec2(170, 0), ImGuiChildFlags_Borders);
    for (int c = 0; c < nch; c++) {
        char l[64]; snprintf(l, sizeof l, "%02X  %s", c, ch_labels[c][0] ? ch_labels[c] : "");
        if (ImGui::Selectable(l, ch_sel == c)) { ch_sel = c; an_sel = 0; step_sel = -1; play_step = 0; }
    }
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("anims", ImVec2(190, 0), ImGuiChildFlags_Borders);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##lbl", "name this character", ch_labels[ch_sel], sizeof ch_labels[ch_sel])) ch_labels_io(true);
    K98Step st[256];
    int na = k98_anim_count(ch_sel);
    if (ImGui::BeginTable("an", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("anim"); ImGui::TableSetupColumn("frames"); ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (int a = 0; a < na; a++) {
            int n = k98_steps(ch_sel, a, st, 256), frames = 0; bool atk = false, loop = false;
            for (int k = 0; k < n; k++) {
                if (!(st[k].b[0] & 0x80)) frames += k98_step_frames(&st[k]);
                if (st[k].b[0] == 0xFD && k98_box_slot(&st[k]) == 0) atk = true;
                if (st[k].b[0] == 0xFF) loop = true;
            }
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            char id[16]; snprintf(id, sizeof id, "%02X", a);
            if (ImGui::Selectable(id, an_sel == a, ImGuiSelectableFlags_SpanAllColumns)) { an_sel = a; step_sel = -1; play_step = 0; play_left = 0; }
            ImGui::TableNextColumn(); ImGui::Text("%d%s", frames, loop ? " loop" : "");
            ImGui::TableNextColumn(); if (atk) ImGui::TextColored(ImVec4(1, .35f, .3f, 1), "hit");
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginGroup();
    int n = k98_steps(ch_sel, an_sel, st, 256);
    /* which show step is on screen: the selected one, or the player's */
    int show_steps[256], ns = 0;
    for (int k = 0; k < n; k++) if (!(st[k].b[0] & 0x80)) show_steps[ns++] = k;
    if (ch_play && ns) {
        if (--play_left <= 0) {
            play_step = (play_step + 1) % ns;
            play_left = k98_step_frames(&st[show_steps[play_step]]);
        }
    }
    int cur = -1;
    if (step_sel >= 0 && step_sel < n && !(st[step_sel].b[0] & 0x80) && !ch_play) cur = step_sel;
    else if (ns) cur = show_steps[play_step % ns];

    ImGui::Text("%s %02X, animation %02X: script at P-ROM %06X, %d steps", ch_labels[ch_sel][0] ? ch_labels[ch_sel] : "character",
                ch_sel, an_sel, k98_script(ch_sel, an_sel), n);
    if (ImGui::Button(ch_play ? "Pause" : "Play")) { ch_play = !ch_play; play_left = 0; }
    ImGui::SameLine(); if (ImGui::Button("<")) { ch_play = false; play_step = ns ? (play_step + ns - 1) % ns : 0; step_sel = ns ? show_steps[play_step] : -1; }
    ImGui::SameLine(); if (ImGui::Button(">")) { ch_play = false; play_step = ns ? (play_step + 1) % ns : 0; step_sel = ns ? show_steps[play_step] : -1; }
    ImGui::SameLine(); ImGui::Checkbox("face right", &ch_flip);
    ImGui::SameLine(); ImGui::Checkbox("boxes", &ch_boxes);
    ImGui::SameLine(); ImGui::SetNextItemWidth(80); ImGui::SliderInt("zoom", &ch_zoom, 1, 4, "%dx");

    /* preview: 256x192, the character's origin (feet) at (128, 176) */
    const int PW = 256, PH = 192, OX = 128, OY = 176;
    std::vector<uint32_t> img((size_t)PW * PH, 0xFF283038u);
    for (int x = 0; x < PW; x++) img[(size_t)OY * PW + x] = 0xFF485058u;   /* the floor */
    K98Graphic g = {}; K98Frame f = {};
    bool drawn = false;
    if (cur >= 0) {
        k98_graphic(ch_sel, k98_step_graphic(&st[cur]), &g);
        drawn = k98_frame(ch_sel, g.frame, &f);
        if (drawn) k98_draw(&f, &g, ng->pal[ng->pal_bank], img.data(), PW, PH, OX, OY, ch_flip);
    }
    ch_tex.upload(img.data(), PW, PH);
    ImVec2 o = ImGui::GetCursorScreenPos();
    ImGui::Image(ch_tex.id(), ImVec2((float)PW * ch_zoom, (float)PH * ch_zoom));
    if (ch_boxes && cur >= 0) {         /* the boxes set by the box steps up to the shown step */
        int box[4][4]; bool have[4] = { false, false, false, false };
        for (int k = 0; k <= cur; k++)
            if (st[k].b[0] == 0xFD) {
                int sl = k98_box_slot(&st[k]);
                box[sl][0] = (int8_t)st[k].b[2]; box[sl][1] = (int8_t)st[k].b[3]; box[sl][2] = st[k].b[4]; box[sl][3] = st[k].b[5];
                have[sl] = true;
            }
        ImDrawList *dl = ImGui::GetWindowDrawList();
        for (int sl = 0; sl < 4; sl++) if (have[sl]) {
            float cx = (float)(ch_flip ? -box[sl][0] : box[sl][0]);
            ImVec2 a(o.x + (OX + cx - box[sl][2]) * ch_zoom, o.y + (OY + box[sl][1] - box[sl][3]) * ch_zoom);
            ImVec2 b(o.x + (OX + cx + box[sl][2]) * ch_zoom, o.y + (OY + box[sl][1] + box[sl][3]) * ch_zoom);
            ImU32 col = sl == 0 ? IM_COL32(255, 60, 50, 255) : IM_COL32(70, 140, 255, 255);
            dl->AddRect(a, b, col, 0, 0, 2.0f);
            dl->AddRectFilled(a, b, sl == 0 ? IM_COL32(255, 60, 50, 50) : IM_COL32(70, 140, 255, 35));
        }
    }
    if (cur >= 0 && !drawn) ImGui::TextColored(ImVec4(1, .7f, .2f, 1), "frame %03X uses sprite map format %d, not decoded yet", g.frame, f.format);
    else if (cur >= 0) ImGui::TextDisabled("graphic %d: frame %03X, offset %d,%d, %dx%d tiles, palette %02X (from palette RAM)",
                                           k98_step_graphic(&st[cur]), g.frame, g.x, g.y, f.cols, f.rows, f.pal);

    /* the script, editable */
    ImGui::BeginChild("steps", ImVec2(0, 0), ImGuiChildFlags_Borders);
    for (int k = 0; k < n; k++) {
        ImGui::PushID(k);
        uint8_t op = st[k].b[0];
        uint32_t r = st[k].rom;
        bool on = k == cur;
        char lab[32]; snprintf(lab, sizeof lab, "%06X %-6s", r, k98_op_name(op));
        if (ImGui::Selectable(lab, on || step_sel == k, 0, ImVec2(150, 0))) { step_sel = k; ch_play = false;
            for (int q = 0; q < ns; q++) if (show_steps[q] == k) play_step = q; }
        ImGui::SameLine();
        if (!(op & 0x80)) {
            int fr = op + 1;
            ImGui::SetNextItemWidth(70);
            if (ImGui::InputInt("frames", &fr, 0, 0)) { if (fr < 1) fr = 1; if (fr > 128) fr = 128; ng->prom[r] = (uint8_t)(fr - 1); }
            ImGui::SameLine(); edit_word("graphic", r + 2, false, false);
            ImGui::SameLine(); ImGui::TextDisabled("state %02X %02X %02X", st[k].b[1], st[k].b[4], st[k].b[5]);
        } else if (op == 0xFD) {
            int slot = k98_box_slot(&st[k]), type = k98_box_type(&st[k]);
            ImGui::TextColored(slot == 0 ? ImVec4(1, .4f, .35f, 1) : ImVec4(.45f, .65f, 1, 1), slot == 0 ? "attack" : "body %d", slot);
            ImGui::SameLine(); ImGui::SetNextItemWidth(60);
            if (ImGui::InputInt("type", &type, 0, 0)) ng->prom[r + 1] = (uint8_t)((type & 0x3F) << 2 | slot);
            ImGui::SameLine(); edit_byte("x", r + 2, true, -128, 127);
            ImGui::SameLine(); edit_byte("y", r + 3, true, -128, 127);
            ImGui::SameLine(); edit_byte("half w", r + 4, false, 0, 255);
            ImGui::SameLine(); edit_byte("half h", r + 5, false, 0, 255);
        } else if (op == 0xFC) {
            edit_word("sound id", r + 2, false, true);
        } else if (op == 0xFB) {
            edit_word("pixels", r + 2, true, false);
        } else if (op == 0xFA) {
            edit_byte("object", r + 1, false, 0, 255);
            ImGui::SameLine(); edit_word("x", r + 2, true, false);
            ImGui::SameLine(); edit_word("y", r + 4, true, false);
        } else ImGui::TextDisabled("%02X %02X %02X %02X %02X", st[k].b[1], st[k].b[2], st[k].b[3], st[k].b[4], st[k].b[5]);
        ImGui::PopID();
    }
    if (n && ImGui::Button("Revert this animation")) mod_revert(REG_P, st[0].rom, (uint32_t)n * 6);
    ImGui::EndChild();
    ImGui::EndGroup();
}
