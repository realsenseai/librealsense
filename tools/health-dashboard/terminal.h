// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>


namespace style {
    constexpr const char * NORMAL = "";
    constexpr const char * BOLD = "\x1b[1m";
    constexpr const char * DIM = "\x1b[90m";
    constexpr const char * RED = "\x1b[31m";
    constexpr const char * GREEN = "\x1b[32m";
    constexpr const char * YELLOW = "\x1b[33m";
    constexpr const char * CYAN = "\x1b[36m";
    constexpr const char * GREEN_BADGE = "\x1b[1;30;42m";
    constexpr const char * YELLOW_BADGE = "\x1b[1;30;43m";
    constexpr const char * RED_BADGE = "\x1b[1;97;41m";
}


// Text in several styles, that knows how many columns it takes. Every character must be one column wide.
class styled_text
{
public:
    styled_text & add( std::string const & utf8, const char * style = style::NORMAL );
    styled_text & add( styled_text const & other );
    styled_text & pad_to( size_t width );

    size_t width() const { return _width; }

    // Exactly `width` columns, cut or filled with spaces
    std::string render( size_t width ) const;

private:
    std::vector< std::pair< std::string, const char * > > _parts;
    size_t _width = 0;
};


// Takes over the whole screen, and gives it back as it was when destroyed
class terminal
{
public:
    // Whether both the input and the output are an interactive terminal
    static bool is_interactive();

    terminal();
    ~terminal();
    terminal( terminal const & ) = delete;
    terminal & operator=( terminal const & ) = delete;

    struct dimensions
    {
        size_t columns, rows;
    };
    dimensions size() const;

    void draw( std::vector< std::string > const & lines );

    // The next key that was pressed, or 0. Does not wait.
    char read_key();

private:
    struct saved_state;
    std::unique_ptr< saved_state > _saved;
};
