#pragma once

#include "LyricsFetcher.hpp"
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <utility>

class LyricsLayout {
public:
    struct Row {
        ImVec2 text{};
        ImVec2 activeText{};
        float offset = 0;
        float height = 0;
        float activeHeight = 0;
        bool heading = false;
    };

    void update(const std::shared_ptr<const LyricsResult>& lyrics, float width, int tier,
                ImFont* normal, ImFont* active, ImFont* heading, float fontScale) {
        if (m_lyrics == lyrics && m_width == width && m_tier == tier && m_normal == normal &&
            m_active == active && m_heading == heading && m_fontScale == fontScale) return;
        m_lyrics = lyrics;
        m_width = width;
        m_tier = tier;
        m_normal = normal;
        m_active = active;
        m_heading = heading;
        m_fontScale = fontScale;
        m_rows.clear();
        m_rows.reserve(lyrics->lines.size());
        m_totalHeight = 0;
        const float gap = tier == 2 ? 6.0f : 4.0f;
        const bool synced = lyrics->status == LyricsStatus::FoundSynced;
        for (const auto& line : lyrics->lines) {
            Row row;
            row.offset = m_totalHeight;
            row.heading = !synced && !line.text.empty() && line.text.front() == '[' && line.text.back() == ']';
            if (synced) {
                row.text = measure(normal, line.text);
                row.activeText = measure(active, line.text);
                row.height = row.text.y + (14.0f + (tier == 2 ? 6.0f : 2.0f * tier));
                row.activeHeight = row.activeText.y + 20.0f + 4.0f * tier;
            } else if (line.text.empty()) {
                row.height = 14.0f;
            } else {
                row.text = measure(row.heading ? heading : normal, line.text);
                row.height = row.text.y + (row.heading ? 22.0f : 0.0f);
            }
            m_totalHeight += row.height + gap;
            m_rows.push_back(row);
        }
    }

    const Row& row(int index) const { return m_rows[index]; }

    float offset(int index, int active) const {
        const float normal = index == static_cast<int>(m_rows.size()) ? m_totalHeight : m_rows[index].offset;
        return normal + (active >= 0 && index > active ? m_rows[active].activeHeight - m_rows[active].height : 0.0f);
    }

    std::pair<int, int> visibleRows(float top, float bottom, int active) const {
        const auto rowAfter = [&](float y) {
            const auto it = std::upper_bound(m_rows.begin(), m_rows.end(), y, [&](float value, const Row& row) {
                return value < offset(static_cast<int>(&row - m_rows.data()), active);
            });
            return static_cast<int>(it - m_rows.begin());
        };
        return {std::max(0, rowAfter(top) - 1), rowAfter(bottom)};
    }

    float textWidth() const { return m_width; }

private:
    ImVec2 measure(ImFont* font, const std::string& text) const {
        auto size = font->CalcTextSizeA(font->FontSize * m_fontScale, FLT_MAX, m_width,
                                        text.data(), text.data() + text.size());
        size.x = std::ceil(size.x);
        return size;
    }

    std::shared_ptr<const LyricsResult> m_lyrics;
    std::vector<Row> m_rows;
    ImFont* m_normal = nullptr;
    ImFont* m_active = nullptr;
    ImFont* m_heading = nullptr;
    float m_width = 0;
    float m_fontScale = 0;
    float m_totalHeight = 0;
    int m_tier = -1;
};
