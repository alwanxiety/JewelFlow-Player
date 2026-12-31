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
        size_t firstSpan = 0;
        size_t endSpan = 0;
        float offset = 0;
        float height = 0;
        bool heading = false;
        ImFont* activeFont = nullptr;
    };

    void update(const std::shared_ptr<const LyricsResult>& lyrics, float width, int tier,
                ImFont* normal, ImFont* heading, int activeIndex = -1, ImFont* activeFont = nullptr, bool plainEnhanced = false) {
        const bool sameBase = m_lyrics == lyrics && m_width == width && m_tier == tier && m_normal == normal &&
            m_heading == heading && m_activeFont == activeFont && m_plainEnhanced == plainEnhanced;
        if (sameBase) {
            if (m_activeIndex == activeIndex) return;
            m_activeIndex = activeIndex;
            if (lyrics->status != LyricsStatus::FoundSynced) return;
            const float gap = tier == 2 ? 8.0f : 6.0f;
            float total = 0.0f;
            for (size_t i = 0; i < m_rows.size(); ++i) {
                Row& row = m_rows[i];
                const bool isActive = static_cast<int>(i) == activeIndex;
                ImFont* rowFont = (isActive && activeFont) ? activeFont : normal;
                row.activeFont = rowFont == normal ? nullptr : rowFont;
                const size_t lineCount = row.endSpan - row.firstSpan;
                const float textHeight = lineCount > 0
                    ? rowFont->FontSize + static_cast<float>(lineCount - 1) * rowFont->FontSize * m_lineSpacing
                    : rowFont->FontSize;
                row.text.y = textHeight;
                row.offset = total;
                row.height = textHeight + (14.0f + (tier == 2 ? 6.0f : 2.0f * tier)) +
                             (isActive ? (tier >= 1 ? 8.0f : 6.0f) : 0.0f);
                total += row.height + gap;
            }
            m_totalHeight = total;
            return;
        }
        m_lyrics = lyrics;
        m_width = width;
        m_tier = tier;
        m_normal = normal;
        m_heading = heading;
        m_activeIndex = activeIndex;
        m_activeFont = activeFont;
        m_plainEnhanced = plainEnhanced;
        m_rows.clear();
        m_spans.clear();
        m_rows.reserve(lyrics->lines.size());
        m_totalHeight = 0;
        const bool synced = lyrics->status == LyricsStatus::FoundSynced;
        m_lineSpacing = synced ? kLineSpacing : (plainEnhanced ? kPlainLineSpacing : kLineSpacing);
        const float gap = synced ? (tier == 2 ? 8.0f : 6.0f) : (plainEnhanced ? 9.0f : 5.0f);
        const auto isHeadingLine = [](const std::string& text) {
            const char* begin = text.c_str();
            const char* end = begin + text.size();
            while (begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r')) ++begin;
            while (end > begin && (*(end - 1) == ' ' || *(end - 1) == '\t' || *(end - 1) == '\r')) --end;
            return begin < end && *begin == '[' && *(end - 1) == ']';
        };
        for (size_t index = 0; index < lyrics->lines.size(); ++index) {
            const auto& line = lyrics->lines[index];
            Row row;
            row.offset = m_totalHeight;
            row.heading = !synced && isHeadingLine(line.text);
            if (synced) {
                const bool isActive = static_cast<int>(index) == activeIndex;
                ImFont* rowFont = (isActive && activeFont) ? activeFont : normal;
                row.activeFont = rowFont == normal ? nullptr : rowFont;
                row.firstSpan = m_spans.size();
                // Переносы считаем заранее по активному размеру, чтобы строка не перестраивалась при активации.
                row.text = wrap(activeFont ? activeFont : normal, line.text);
                row.endSpan = m_spans.size();
                const size_t lineCount = row.endSpan - row.firstSpan;
                const float textHeight = lineCount > 0
                    ? rowFont->FontSize + static_cast<float>(lineCount - 1) * rowFont->FontSize * m_lineSpacing
                    : rowFont->FontSize;
                row.text.y = textHeight;
                row.height = textHeight + (14.0f + (tier == 2 ? 6.0f : 2.0f * tier)) +
                             (isActive ? (tier >= 1 ? 8.0f : 6.0f) : 0.0f);
            } else if (line.text.empty()) {
                row.height = 10.0f;
            } else {
                row.firstSpan = m_spans.size();
                row.text = wrap(row.heading ? heading : normal, line.text);
                row.endSpan = m_spans.size();
                row.height = row.text.y;
            }
            m_totalHeight += row.height + gap;
            m_rows.push_back(row);
        }
    }

    const Row& row(int index) const { return m_rows[index]; }

    float offset(int index) const {
        return index == static_cast<int>(m_rows.size()) ? m_totalHeight : m_rows[index].offset;
    }

    std::pair<int, int> visibleRows(float top, float bottom) const {
        const auto rowAfter = [&](float y) {
            const auto it = std::upper_bound(m_rows.begin(), m_rows.end(), y, [](float value, const Row& row) {
                return value < row.offset;
            });
            return static_cast<int>(it - m_rows.begin());
        };
        return {std::max(0, rowAfter(top) - 1), rowAfter(bottom)};
    }

    void drawLeft(ImDrawList* draw, int index, ImFont* normalFont,
                  float x, float y, ImU32 color) const {
        const Row& row = m_rows[index];
        ImFont* font = row.activeFont ? row.activeFont : normalFont;
        const char* text = m_lyrics->lines[index].text.data();
        const float size = font->FontSize;
        for (size_t i = row.firstSpan; i < row.endSpan; ++i) {
            const Span& span = m_spans[i];
            draw->AddText(font, size, ImVec2(std::round(x), std::round(y)),
                          color, text + span.first, text + span.last);
            y += size * m_lineSpacing;
        }
    }

    void drawCentered(ImDrawList* draw, int index, ImFont* normalFont,
                      float centerX, float y, ImU32 color) const {
        const Row& row = m_rows[index];
        ImFont* font = row.activeFont ? row.activeFont : normalFont;
        const char* text = m_lyrics->lines[index].text.data();
        const float size = font->FontSize;
        for (size_t i = row.firstSpan; i < row.endSpan; ++i) {
            const Span& span = m_spans[i];
            const float spanWidth = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text + span.first, text + span.last).x;
            draw->AddText(font, size, ImVec2(std::round(centerX - spanWidth * 0.5f), std::round(y)),
                          color, text + span.first, text + span.last);
            y += size * m_lineSpacing;
        }
    }

private:
    struct Span {
        size_t first;
        size_t last;
        float width;
    };
    static constexpr float kLineSpacing = 1.14f;
    static constexpr float kPlainLineSpacing = 1.30f;

    ImVec2 wrap(ImFont* font, const std::string& text) {
        const float size = font->FontSize;
        const char* begin = text.data();
        const char* end = begin + text.size();
        ImVec2 measured(0.0f, size);
        bool hasSpan = false;
        while (begin < end) {
            const char* next = font->CalcWordWrapPositionA(1.0f, begin, end, m_width);
            // At very narrow widths ImGui may return a position inside a UTF-8 character.
            while (next < end && (static_cast<unsigned char>(*next) & 0xC0) == 0x80) ++next;
            const char* last = next;
            while (last > begin && (last[-1] == ' ' || last[-1] == '\t')) --last;
            const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, begin, last).x;
            m_spans.push_back({static_cast<size_t>(begin - text.data()),
                               static_cast<size_t>(last - text.data()), width});
            measured.x = std::max(measured.x, width);
            if (hasSpan) measured.y += size * m_lineSpacing;
            hasSpan = true;
            begin = next;
            while (begin < end && (*begin == ' ' || *begin == '\t')) ++begin;
        }
        return measured;
    }

    std::vector<Span> m_spans;
    std::shared_ptr<const LyricsResult> m_lyrics;
    std::vector<Row> m_rows;
    ImFont* m_normal = nullptr;
    ImFont* m_heading = nullptr;
    float m_width = 0;
    float m_totalHeight = 0;
    int m_tier = -1;
    int m_activeIndex = -1;
    ImFont* m_activeFont = nullptr;
    float m_lineSpacing = kLineSpacing;
    bool m_plainEnhanced = false;
};
