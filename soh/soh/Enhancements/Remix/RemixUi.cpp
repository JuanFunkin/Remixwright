#include "RemixUi.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include <fast/Fast3dGui.h>
#include <ship/Context.h>

#include "soh/SohGui/ImGuiUtils.h"

extern "C" {
#include "z64.h"
#include "macros.h"
#include "variables.h"
}

namespace RemixUi {

namespace {

std::shared_ptr<Fast::Fast3dGui> Gui() {
    return std::dynamic_pointer_cast<Fast::Fast3dGui>(Ship::Context::GetRawInstance()->GetWindow()->GetGui());
}

ImTextureID Named(const std::string& name) {
    auto gui = Gui();
    if (gui == nullptr || !gui->HasTextureByName(name)) {
        return nullptr;
    }
    return gui->GetTextureByName(name);
}

} // namespace

ImTextureID ItemIcon(int item) {
    auto it = itemMapping.find(static_cast<uint32_t>(item));
    return it == itemMapping.end() ? nullptr : Named(it->second.name);
}

ImTextureID QuestIcon(int questItem) {
    auto it = questMapping.find(static_cast<uint32_t>(questItem));
    return it == questMapping.end() ? nullptr : Named(it->second.name);
}

static ImFont* sFont = nullptr;

void SetFont(ImFont* font) {
    sFont = font;
}

ImFont* Font() {
    return sFont != nullptr ? sFont : ImGui::GetFont();
}

float TextWidth(float size, const char* text) {
    return Font()->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
}

void Text(ImDrawList* dl, float size, ImVec2 pos, ImU32 color, const std::string& text) {
    const ImU32 shadow = IM_COL32(0, 0, 0, (color >> IM_COL32_A_SHIFT) * 3 / 4);
    dl->AddText(Font(), size, ImVec2(pos.x + size * 0.07f, pos.y + size * 0.07f), shadow, text.c_str());
    dl->AddText(Font(), size, pos, color, text.c_str());
}

void TextCentered(ImDrawList* dl, float size, ImVec2 center, ImU32 color, const std::string& text) {
    Text(dl, size, ImVec2(center.x - TextWidth(size, text.c_str()) * 0.5f, center.y - size * 0.5f), color, text);
}

float TextWrapped(ImDrawList* dl, float size, float centerX, float y, float width, ImU32 color,
                  const std::string& text) {
    std::string line;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(' ', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string word = text.substr(start, end - start);
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && TextWidth(size, candidate.c_str()) > width) {
            TextCentered(dl, size, ImVec2(centerX, y + size * 0.5f), color, line);
            y += size * 1.3f;
            line = word;
        } else {
            line = candidate;
        }
        start = end + 1;
    }
    if (!line.empty()) {
        TextCentered(dl, size, ImVec2(centerX, y + size * 0.5f), color, line);
        y += size * 1.3f;
    }
    return y;
}

namespace {

void HeartShape(ImDrawList* dl, ImVec2 c, float r, ImU32 color) {
    dl->AddCircleFilled(ImVec2(c.x - r * 0.48f, c.y - r * 0.28f), r * 0.55f, color, 16);
    dl->AddCircleFilled(ImVec2(c.x + r * 0.48f, c.y - r * 0.28f), r * 0.55f, color, 16);
    dl->AddTriangleFilled(ImVec2(c.x - r * 0.99f, c.y - r * 0.12f), ImVec2(c.x + r * 0.99f, c.y - r * 0.12f),
                          ImVec2(c.x, c.y + r * 0.92f), color);
}

} // namespace

void Heart(ImDrawList* dl, ImVec2 c, float r, float fill) {
    HeartShape(dl, c, r * 1.18f, IM_COL32(255, 196, 80, 255));
    HeartShape(dl, c, r, IM_COL32(52, 20, 20, 255));
    if (fill > 0.0f) {
        dl->PushClipRect(ImVec2(c.x - r * 1.2f, c.y - r * 1.2f),
                         ImVec2(c.x - r * 1.05f + 2.1f * r * std::min(fill, 1.0f), c.y + r * 1.2f), true);
        HeartShape(dl, c, r, IM_COL32(230, 60, 36, 255));
        dl->AddCircleFilled(ImVec2(c.x - r * 0.45f, c.y - r * 0.42f), r * 0.18f, IM_COL32(255, 170, 140, 255), 8);
        dl->PopClipRect();
    }
}

void Hearts(ImDrawList* dl, ImVec2 pos, float radius, int health, int capacity) {
    const int count = capacity / 16;
    for (int i = 0; i < count; i++) {
        const float fill = std::clamp((health - i * 16) / 16.0f, 0.0f, 1.0f);
        Heart(dl, ImVec2(pos.x + radius + (i % 10) * radius * 2.4f, pos.y + radius + (i / 10) * radius * 2.4f), radius,
              fill);
    }
}

void Medallions(ImDrawList* dl, ImVec2 c, float radius, uint32_t questItems) {
    auto one = [&](ImVec2 p, int quest, ImU32 color, float r) {
        const bool owned = (questItems & (1u << quest)) != 0;
        dl->AddCircleFilled(p, r, IM_COL32(58, 44, 26, 255), 18);
        ImTextureID tex = owned ? QuestIcon(quest) : nullptr;
        if (tex != nullptr) {
            dl->AddImage(tex, ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r));
        } else {
            dl->AddCircle(p, r * 0.8f, owned ? color : IM_COL32(132, 110, 72, 255), 18, r * 0.18f);
            if (owned) {
                dl->AddCircleFilled(p, r * 0.55f, color, 18);
            }
        }
    };
    dl->AddNgon(c, radius * 1.12f, IM_COL32(150, 122, 74, 255), 6, radius * 0.05f);

    // Medallions clockwise from the top: Light, Forest, Fire, Water, Spirit, Shadow
    const int quests[6] = { QUEST_MEDALLION_LIGHT, QUEST_MEDALLION_FOREST, QUEST_MEDALLION_FIRE,
                            QUEST_MEDALLION_WATER, QUEST_MEDALLION_SPIRIT, QUEST_MEDALLION_SHADOW };
    const ImU32 colors[6] = { IM_COL32(240, 222, 90, 255), IM_COL32(100, 200, 80, 255), IM_COL32(230, 90, 50, 255),
                              IM_COL32(70, 140, 235, 255), IM_COL32(235, 150, 50, 255), IM_COL32(170, 100, 215, 255) };
    for (int i = 0; i < 6; i++) {
        const float a = -1.5707963f + i * 1.0471976f;
        one(ImVec2(c.x + std::cos(a) * radius * 0.8f, c.y + std::sin(a) * radius * 0.8f), quests[i], colors[i],
            radius * 0.23f);
    }
    one(ImVec2(c.x - radius * 0.38f, c.y), QUEST_KOKIRI_EMERALD, IM_COL32(100, 220, 90, 255), radius * 0.2f);
    one(c, QUEST_GORON_RUBY, IM_COL32(230, 60, 60, 255), radius * 0.2f);
    one(ImVec2(c.x + radius * 0.38f, c.y), QUEST_ZORA_SAPPHIRE, IM_COL32(70, 150, 240, 255), radius * 0.2f);
}

void Triforce(ImDrawList* dl, ImVec2 c, float s, ImU32 color) {
    auto tri = [&](float x, float y) {
        dl->AddTriangleFilled(ImVec2(x, y - s * 0.25f), ImVec2(x - s * 0.25f, y + s * 0.2f),
                              ImVec2(x + s * 0.25f, y + s * 0.2f), color);
    };
    tri(c.x, c.y - s * 0.22f);
    tri(c.x - s * 0.26f, c.y + s * 0.24f);
    tri(c.x + s * 0.26f, c.y + s * 0.24f);
}

void Panel(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 fill, ImU32 edge, float thickness) {
    auto outline = [&](float inset, ImVec2* p) {
        const ImVec2 m(a.x + inset, a.y + inset);
        const ImVec2 n(b.x - inset, b.y - inset);
        p[0] = ImVec2(m.x + cut, m.y);
        p[1] = ImVec2(n.x - cut, m.y);
        p[2] = ImVec2(n.x, m.y + cut);
        p[3] = ImVec2(n.x, n.y - cut);
        p[4] = ImVec2(n.x - cut, n.y);
        p[5] = ImVec2(m.x + cut, n.y);
        p[6] = ImVec2(m.x, n.y - cut);
        p[7] = ImVec2(m.x, m.y + cut);
    };
    ImVec2 p[8];
    outline(0.0f, p);
    dl->AddConvexPolyFilled(p, 8, fill);
    dl->AddPolyline(p, 8, edge, ImDrawFlags_Closed, thickness);
    outline(thickness * 2.5f, p);
    dl->AddPolyline(p, 8, (edge & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 90), ImDrawFlags_Closed, 1.0f);
}

} // namespace RemixUi
