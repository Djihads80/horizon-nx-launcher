//! Modrinth writes project pages in Markdown. This is the little of it a console screen uses: headings,
//! paragraphs, bullets, and bold or italic inside them. Pictures, links and HTML tags are dropped — a
//! link is kept by the words you would click.
#pragma once

#include <string>
#include <vector>

namespace launcher
{

struct Span
{
    std::string text;
    bool bold   = false;
    bool italic = false;
};

enum class BlockKind
{
    Paragraph,
    Heading1,
    Heading2,
    Heading3,
    Bullet,
};

struct Block
{
    BlockKind kind = BlockKind::Paragraph;
    std::vector<Span> spans;
};

/// One project's description as blocks of styled words.
std::vector<Block> markdownBlocks(const std::string& markdown);

} // namespace launcher
