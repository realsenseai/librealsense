// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "terminal.h"

#include <cstdio>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <conio.h>
#include <io.h>
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif
#else
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>
#endif


namespace {


constexpr const char * RESET = "\x1b[0m";


bool is_first_byte_of_character( char c )
{
    return ( static_cast< unsigned char >( c ) & 0xC0 ) != 0x80;
}


void write( std::string const & text )
{
    std::fwrite( text.data(), 1, text.size(), stdout );
    std::fflush( stdout );
}


}  // namespace


styled_text & styled_text::add( std::string const & utf8, const char * style )
{
    for( char c : utf8 )
        _width += is_first_byte_of_character( c );
    _parts.emplace_back( utf8, style );
    return *this;
}


styled_text & styled_text::add( styled_text const & other )
{
    _parts.insert( _parts.end(), other._parts.begin(), other._parts.end() );
    _width += other._width;
    return *this;
}


styled_text & styled_text::pad_to( size_t width )
{
    if( _width < width )
        add( std::string( width - _width, ' ' ) );
    return *this;
}


std::string styled_text::render( size_t width ) const
{
    bool const is_cut = _width > width;
    size_t const text_width = is_cut && width ? width - 1 : width;
    std::string result;
    size_t column = 0;
    for( auto const & part : _parts )
    {
        result += part.second;
        for( char c : part.first )
        {
            if( is_first_byte_of_character( c ) && column++ >= text_width )
            {
                if( width )
                    result += "…";
                return result + RESET;
            }
            result += c;
        }
        result += RESET;
    }
    return result.append( width - column, ' ' );
}


#ifdef _WIN32


struct terminal::saved_state
{
    DWORD output_mode = 0;
    UINT code_page = 0;
};


static HANDLE console_output()
{
    return GetStdHandle( STD_OUTPUT_HANDLE );
}


bool terminal::is_interactive()
{
    return _isatty( _fileno( stdin ) ) && _isatty( _fileno( stdout ) );
}


terminal::terminal()
    : _saved( new saved_state )
{
    _saved->code_page = GetConsoleOutputCP();
    if( ! GetConsoleMode( console_output(), &_saved->output_mode )
        || ! SetConsoleMode( console_output(), _saved->output_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING ) )
        throw std::runtime_error( "This console can't show the dashboard; use --plain" );
    SetConsoleOutputCP( CP_UTF8 );
    write( "\x1b[?1049h\x1b[?25l\x1b[?7l" );
}


terminal::~terminal()
{
    write( "\x1b[?7h\x1b[?25h\x1b[?1049l" );
    SetConsoleOutputCP( _saved->code_page );
    SetConsoleMode( console_output(), _saved->output_mode );
}


terminal::dimensions terminal::size() const
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    if( ! GetConsoleScreenBufferInfo( console_output(), &info ) )
        return { 80, 24 };
    return { size_t( info.srWindow.Right - info.srWindow.Left + 1 ), size_t( info.srWindow.Bottom - info.srWindow.Top + 1 ) };
}


char terminal::read_key()
{
    return _kbhit() ? char( _getch() ) : 0;
}


#else


struct terminal::saved_state
{
    termios input_mode;
};


bool terminal::is_interactive()
{
    return isatty( STDIN_FILENO ) && isatty( STDOUT_FILENO );
}


terminal::terminal()
    : _saved( new saved_state )
{
    if( tcgetattr( STDIN_FILENO, &_saved->input_mode ) )
        throw std::runtime_error( "This terminal can't show the dashboard; use --plain" );
    termios mode = _saved->input_mode;
    mode.c_lflag &= ~tcflag_t( ICANON | ECHO );  // keys arrive without Enter; Ctrl+C is still a signal
    tcsetattr( STDIN_FILENO, TCSANOW, &mode );
    // The alternate screen, with no cursor and no line wrap
    write( "\x1b[?1049h\x1b[?25l\x1b[?7l" );
}


terminal::~terminal()
{
    write( "\x1b[?7h\x1b[?25h\x1b[?1049l" );
    tcsetattr( STDIN_FILENO, TCSANOW, &_saved->input_mode );
}


terminal::dimensions terminal::size() const
{
    winsize size;
    if( ioctl( STDOUT_FILENO, TIOCGWINSZ, &size ) || ! size.ws_col || ! size.ws_row )
        return { 80, 24 };
    return { size.ws_col, size.ws_row };
}


char terminal::read_key()
{
    fd_set inputs;
    FD_ZERO( &inputs );
    FD_SET( STDIN_FILENO, &inputs );
    timeval no_wait = { 0, 0 };
    char key = 0;
    if( select( STDIN_FILENO + 1, &inputs, nullptr, nullptr, &no_wait ) > 0 && ::read( STDIN_FILENO, &key, 1 ) == 1 )
        return key;
    return 0;
}


#endif


void terminal::draw( std::vector< std::string > const & lines )
{
    // Over the previous screen, in one write: clearing it first would flicker
    std::string screen = "\x1b[H";
    for( size_t i = 0; i < lines.size(); ++i )
    {
        if( i )
            screen += "\r\n";
        screen += "\x1b[K" + lines[i];  // erasing after a full line would take its last character
    }
    write( screen + "\x1b[J" );
}
