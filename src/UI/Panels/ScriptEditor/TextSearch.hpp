#pragma once

#include "TextBuffer.hpp"
#include "TextTypes.hpp"

#include <cctype>
#include <optional>
#include <string>
#include <vector>

namespace Diligent::ScriptEditor
{
    /// Case-insensitive (ASCII) substring search used by the find bar.
    namespace TextSearch
    {
        /// Byte columns where `query` starts on `line`. Matches do not overlap.
        inline std::vector<int> FindInLine(const std::string& line, const std::string& query)
        {
            std::vector<int> columns;
            if (query.empty() || query.size() > line.size()) return columns;
            for (std::size_t i = 0; i + query.size() <= line.size();)
            {
                std::size_t k = 0;
                while (k < query.size() &&
                       std::tolower(static_cast<unsigned char>(line[i + k])) == std::tolower(static_cast<unsigned char>(query[k])))
                    ++k;
                if (k == query.size())
                {
                    columns.push_back(static_cast<int>(i));
                    i += query.size();
                }
                else
                {
                    ++i;
                }
            }
            return columns;
        }

        inline int CountMatches(const TextBuffer& buffer, const std::string& query)
        {
            int count = 0;
            for (int line = 0; line < buffer.LineCount(); ++line)
                count += static_cast<int>(FindInLine(buffer.Line(line), query).size());
            return count;
        }

        /// Next match starting at or after `from` (forward) or strictly before it (backward), wrapping around.
        inline std::optional<TextRange> Find(const TextBuffer& buffer, const std::string& query,
                                             TextPosition from, bool forward)
        {
            if (query.empty()) return std::nullopt;
            const int lineCount = buffer.LineCount();
            const int length = static_cast<int>(query.size());
            std::optional<TextRange> first, last, hit;
            for (int line = 0; line < lineCount; ++line)
            {
                for (int column : FindInLine(buffer.Line(line), query))
                {
                    const TextRange match{ { line, column }, { line, column + length } };
                    if (!first) first = match;
                    last = match;
                    if (forward && !hit && match.begin >= from) hit = match;
                    if (!forward && match.begin < from) hit = match;
                }
            }
            if (hit) return hit;
            return forward ? first : last;
        }
    }
}
