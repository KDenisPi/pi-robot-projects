/**
 * @file screen_ranges.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief Frequency intervals the screen can show (no SDL here: main.cpp validates --screen_range)
 * @version 0.1
 * @date 2026-12-24
 *
 * @copyright Copyright (c) 2026
 *
 */

#ifndef CMUSIC_SCREEN_RANGES
#define CMUSIC_SCREEN_RANGES

#include <string>
#include <cstdlib>
#include <cctype>

namespace cmusic {

/**
 * @brief One screen interval
 *
 * window - length of the screen FFT in chunks (40 ms each): 1 - 25 Hz per coefficient;
 * 4 - the last 160 ms, 6.25 Hz per coefficient (narrow intervals).
 * full - the whole range on a logarithmic axis (sections), otherwise a linear axis.
 */
struct ScreenRange {
    const char* name;
    int from_hz;
    int to_hz;
    int window;
    bool full;
};

static constexpr ScreenRange screen_ranges[] = {
    {"full",   25,   20000, 1, true},
    {"bass",   20,   250,   4, false},
    {"voice",  50,   350,   4, false},
    {"speech", 300,  3400,  1, false},
    {"middle", 250,  4000,  1, false},
    {"high",   4000, 20000, 1, false}
};

static constexpr int screen_ranges_count = sizeof(screen_ranges)/sizeof(screen_ranges[0]);

/**
 * @brief Index of an interval by name or number (1..count), -1 if unknown
 */
inline int screen_range_index(const std::string& value){
    for(int i=0; i<screen_ranges_count; i++){
        if(value == screen_ranges[i].name)
            return i;
    }

    if(!value.empty() && value.size() <= 2 && std::isdigit(static_cast<unsigned char>(value[0])) && std::isdigit(static_cast<unsigned char>(value.back()))){
        const int idx = std::atoi(value.c_str()) - 1;
        if(idx >= 0 && idx < screen_ranges_count)
            return idx;
    }
    return -1;
}

/**
 * @brief "full|bass|voice|..." for help and error messages
 */
inline std::string screen_range_names(){
    std::string names;
    for(int i=0; i<screen_ranges_count; i++)
        names += (i ? "|" : "") + std::string(screen_ranges[i].name);
    return names;
}

} //namespace

#endif
