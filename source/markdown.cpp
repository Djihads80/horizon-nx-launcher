#include "markdown.hpp"

#include <cctype>

namespace launcher
{
namespace
{

/// Pictures, including the ones wrapped in a link (a button image is `[![label](image)](link)`): nothing
/// a console can draw, so nothing at all — and stripping them first is what keeps the link reader from
/// taking the image apart as if it were a link.
std::string stripPictures(const std::string& in)
{
    std::string out;
    out.reserve(in.size());

    for (size_t i = 0; i < in.size(); i++)
    {
        if (in[i] != '!' || i + 1 >= in.size() || in[i + 1] != '[')
        {
            out += in[i];
            continue;
        }

        // ![alt](url): the brackets balance, then a parenthesised address follows.
        size_t at    = i + 1;
        int brackets = 0;
        for (; at < in.size(); at++)
        {
            if (in[at] == '[')
                brackets++;
            else if (in[at] == ']' && --brackets == 0)
                break;
        }
        if (at >= in.size() || at + 1 >= in.size() || in[at + 1] != '(')
        {
            out += in[i];
            continue;
        }

        int parens = 0;
        size_t end = at + 1;
        for (; end < in.size(); end++)
        {
            if (in[end] == '(')
                parens++;
            else if (in[end] == ')' && --parens == 0)
                break;
            else if (in[end] == '\n')
                break; // an address does not run across lines
        }

        if (end >= in.size() || in[end] != ')')
        {
            out += in[i];
            continue;
        }
        i = end;
    }

    return out;
}

/// Modrinth's descriptions are half HTML: strip tags and entities before anything else, so a tag that
/// spans lines cannot swallow the text around it, and `<b>` becomes the bold it means. A block tag
/// leaves a line break; anything else leaves a space, so two words never run together.
std::string cleanHtml(const std::string& in)
{
    std::string out;
    out.reserve(in.size());

    const auto headingHashes = [](const std::string& name) -> int {
        // <h1>..<h6> is the Markdown the console draws as a heading.
        if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6')
            return name[1] - '0';
        return 0;
    };

    const auto emitsLine = [](const std::string& name) {
        // A tag that starts a block: the text after it is a line of its own.
        return name == "br" || name == "p" || name == "/p" || name == "div" || name == "/div"
            || name == "center" || name == "/center" || name == "li" || name == "/li"
            || (name.size() == 2 && name[0] == 'h' && std::isdigit((unsigned char)name[1]))
            || (name.size() == 3 && name[0] == '/' && name[1] == 'h');
    };

    for (size_t i = 0; i < in.size(); i++)
    {
        if (in[i] == '<')
        {
            const size_t end = in.find('>', i);
            if (end != std::string::npos && end - i < 4000)
            {
                std::string name;
                for (size_t at = i + 1; at < end; at++)
                {
                    const char c = in[at];
                    if (c == ' ' || c == '\t' || c == '\n' || c == '/' && !name.empty())
                        break;
                    name += (char)std::tolower((unsigned char)c);
                }

                if (const int level = headingHashes(name))
                {
                    out += '\n';
                    out.append((size_t)level, '#');
                    out += ' ';
                }
                else if (name == "b" || name == "strong")
                    out += "**";
                else if (name == "/b" || name == "/strong")
                    out += "**";
                else if (name == "i" || name == "em")
                    out += "*";
                else if (name == "/i" || name == "/em")
                    out += "*";
                else
                    out += emitsLine(name) ? '\n' : ' ';

                i = end;
                continue;
            }
        }

        if (in[i] == '&')
        {
            const size_t end = in.find(';', i);
            if (end != std::string::npos && end - i <= 8)
            {
                const std::string name = in.substr(i + 1, end - i - 1);
                std::string found;
                if (name == "nbsp")
                    found = " ";
                else if (name == "amp")
                    found = "&";
                else if (name == "lt")
                    found = "<";
                else if (name == "gt")
                    found = ">";
                else if (name == "quot")
                    found = "\"";
                else if (name == "apos" || name == "#39")
                    found = "'";
                else if (name == "mdash")
                    found = "\u2014";
                else if (name == "ndash")
                    found = "\u2013";
                else if (name == "hellip")
                    found = "\u2026";

                if (!found.empty())
                {
                    out += found;
                    i = end;
                    continue;
                }
            }
        }

        // Every spacing character is one space: a tab is not a glyph, and a console font draws it as a
        // box.
        if (in[i] == '\t' || in[i] == '\r')
        {
            out += ' ';
            continue;
        }

        // A non-breaking space is a space; nothing more.
        if ((unsigned char)in[i] == 0xC2 && i + 1 < in.size() && (unsigned char)in[i + 1] == 0xA0)
        {
            out += ' ';
            i++;
            continue;
        }

        // A character the console's fonts do not have draws as an empty box: emoji, pictographs and the
        // private-use codes some project pages put in their headings are dropped rather than shown.
        const unsigned char byte = (unsigned char)in[i];
        if (byte >= 0xE0 && i + 2 < in.size())
        {
            unsigned int code = 0;
            size_t length     = 0;
            if ((byte & 0xF0) == 0xE0)
            {
                code   = ((byte & 0x0Fu) << 12) | (((unsigned char)in[i + 1] & 0x3Fu) << 6)
                    | ((unsigned char)in[i + 2] & 0x3Fu);
                length = 3;
            }
            else if ((byte & 0xF8) == 0xF0 && i + 3 < in.size())
            {
                code = ((byte & 0x07u) << 18) | (((unsigned char)in[i + 1] & 0x3Fu) << 12)
                    | (((unsigned char)in[i + 2] & 0x3Fu) << 6) | ((unsigned char)in[i + 3] & 0x3Fu);
                length = 4;
            }

            const bool box = code >= 0xE000 && code <= 0xF8FF     // private use
                || code >= 0x1F000 && code <= 0x1FAFF             // emoji
                || code >= 0x2600 && code <= 0x27BF               // symbols
                || code >= 0xFE00 && code <= 0xFE0F               // variation selectors
                || code == 0x200D;                                // zero-width joiner

            if (box)
            {
                i += length - 1;
                continue;
            }
        }

        out += in[i];
    }

    std::string tidy;
    tidy.reserve(out.size());
    bool lastSpace = true; // also swallows the spaces at the very start
    for (char c : out)
    {
        if (c == ' ')
        {
            if (lastSpace)
                continue;
            lastSpace = true;
        }
        else if (c == '\n')
            lastSpace = true;
        else
            lastSpace = false;
        tidy += c;
    }

    return tidy;
}

/// The words of one line, with the emphasis markers taken off. Pictures go entirely; a link keeps the
/// words it shows; HTML tags and escapes are dropped the way the plain-text reader drops them.
void inlineSpans(const std::string& line, std::vector<Span>& out)
{
    Span span;
    const auto flush = [&] {
        if (!span.text.empty())
            out.push_back(span);
        span.text.clear();
    };

    for (size_t i = 0; i < line.size(); i++)
    {
        const char c = line[i];

        // A picture: ![alt](url) — nothing a label can show, so nothing at all.
        if (c == '!' && i + 1 < line.size() && line[i + 1] == '[')
        {
            const size_t close = line.find(']', i);
            const size_t end   = close == std::string::npos ? std::string::npos : line.find(')', close);
            if (close != std::string::npos && end != std::string::npos)
            {
                i = end;
                continue;
            }
        }

        // A link: keep what it says.
        if (c == '[')
        {
            const size_t close = line.find(']', i);
            const size_t paren = close == std::string::npos ? std::string::npos : line.find('(', close);
            const size_t end   = paren == std::string::npos ? std::string::npos : line.find(')', paren);
            if (close != std::string::npos && paren == close + 1 && end != std::string::npos)
            {
                span.text += line.substr(i + 1, close - i - 1);
                i = end;
                continue;
            }
        }

        // Emphasis. Two of a kind is bold, one is italic; either toggles.
        if (c == '*' || c == '_')
        {
            const bool twice = i + 1 < line.size() && line[i + 1] == c;
            flush();
            span.bold   = twice ? !span.bold : span.bold;
            span.italic = twice ? span.italic : !span.italic;
            if (twice)
                i++;
            continue;
        }

        // Code ticks and heading hashes are noise around the words.
        if (c == '`')
            continue;

        // A backslash escapes the character after it.
        if (c == '\\' && i + 1 < line.size())
        {
            span.text += line[++i];
            continue;
        }

        span.text += c;
    }

    flush();

    // Trailing spaces at the edges of a span would read as gaps between words.
    for (Span& kept : out)
    {
        while (!kept.text.empty() && kept.text.front() == ' ')
            kept.text.erase(kept.text.begin());
        while (!kept.text.empty() && kept.text.back() == ' ')
            kept.text.pop_back();
    }
}

bool numberedItem(const std::string& line)
{
    size_t i = 0;
    while (i < line.size() && std::isdigit((unsigned char)line[i]))
        i++;
    return i > 0 && i + 1 < line.size() && line[i] == '.' && line[i + 1] == ' ';
}

} // namespace

std::vector<Block> markdownBlocks(const std::string& source)
{
    const std::string markdown = cleanHtml(stripPictures(source));
    std::vector<Block> blocks;
    Block paragraph;
    bool inCode = false;

    const auto closeParagraph = [&] {
        if (!paragraph.spans.empty())
            blocks.push_back(paragraph);
        paragraph = Block { };
        paragraph.kind = BlockKind::Paragraph;
    };

    std::string line;
    size_t at = 0;
    while (at <= markdown.size())
    {
        const size_t end = markdown.find('\n', at);
        line = markdown.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at   = end == std::string::npos ? markdown.size() + 1 : end + 1;

        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        // A fenced code block is drawn as plain paragraphs: a console has one font.
        if (line.rfind("```", 0) == 0)
        {
            closeParagraph();
            inCode = !inCode;
            continue;
        }

        if (!inCode && line.empty())
        {
            closeParagraph();
            continue;
        }

        if (!inCode)
        {
            // A heading: one, two or three hashes and a space.
            size_t hashes = 0;
            while (hashes < line.size() && line[hashes] == '#')
                hashes++;

            if (hashes >= 1 && hashes <= 6 && hashes < line.size() && line[hashes] == ' ')
            {
                closeParagraph();
                Block heading;
                heading.kind = hashes == 1 ? BlockKind::Heading1
                    : (hashes == 2 ? BlockKind::Heading2 : BlockKind::Heading3);
                inlineSpans(line.substr(hashes + 1), heading.spans);
                if (!heading.spans.empty())
                    blocks.push_back(heading);
                continue;
            }

            // A bullet, or a numbered item: both read as a bullet.
            const bool dashed = line.size() > 2
                && (line[0] == '-' || line[0] == '*' || line[0] == '+') && line[1] == ' ';
            if (dashed || numberedItem(line))
            {
                closeParagraph();
                Block bullet;
                bullet.kind = BlockKind::Bullet;
                const size_t marker = dashed ? 2 : line.find(' ') + 1;
                inlineSpans(line.substr(marker), bullet.spans);
                if (!bullet.spans.empty())
                    blocks.push_back(bullet);
                continue;
            }

            // A rule is not a word: skip the line.
            bool rule = line.size() >= 3;
            for (char c : line)
                if (c != '-' && c != '*' && c != '_' && c != ' ')
                    rule = false;
            if (rule)
            {
                closeParagraph();
                continue;
            }
        }

        // Any other line continues the paragraph it is in.
        std::vector<Span> spans;
        inlineSpans(line, spans);
        if (spans.empty())
            continue;

        if (!paragraph.spans.empty())
            paragraph.spans.push_back(Span { " ", false, false });
        paragraph.spans.insert(paragraph.spans.end(), spans.begin(), spans.end());
    }

    closeParagraph();
    return blocks;
}

} // namespace launcher
