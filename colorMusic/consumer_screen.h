/**
 * @file consumer_screen.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief Spectrum bars on a screen (SDL2): a window on the PC, KMSDRM full screen on the Pi
 * @version 0.1
 * @date 2026-12-23
 *
 * @copyright Copyright (c) 2026
 *
 */

#ifndef CMUSIC_CONSUMER_SCREEN
#define CMUSIC_CONSUMER_SCREEN

#include <string>
#include <vector>
#include <algorithm>
#include <iterator>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <csignal>
#include <atomic>
#include <unistd.h>

#include <SDL.h>

#include "logger.h"
#include "consumer.h"
#include "colors.h"
#include "fft_processor.h"

namespace cmusic {

/**
 * @brief Screen consumer
 *
 * Input: levels of all FFT coefficients (25 Hz each, dBFS), not the LED data.
 * Output: bars on a logarithmic frequency axis 0 - 20 kHz; a bar shows the strongest
 * coefficient in its range. The low end has one coefficient (25 Hz) per bar, so it is linear.
 * The vertical scale is _range_db dB below an automatic top level.
 * Bars fall smoothly, peak caps hold for a moment.
 *
 * All SDL calls are made on the worker thread.
 */
class CmrScreen : public Consumer {
public:
    CmrScreen(const int items_count, const bool extend_data, const ConsumerSettings& params)
        : Consumer(items_count, extend_data, params){

        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Skip: " + std::to_string(params.screen_skip()) +
            " Color: " + (params.screen_color() == ConsumerSettings::screen_palette ? std::string("palette") : hex(params.screen_color())));

        _levels.assign(FftProc::levels_count(), -200.0f);
        build_bars();
    }

    virtual ~CmrScreen() {
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__));
    }

    virtual bool start() override {
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__));
        return piutils::Threaded::start<CmrScreen>(this);
    }

    virtual const bool is_ready() override {
        return !_failed;
    }

    /**
     * @brief The screen has its own frame skipping (--screen_skip)
     */
    virtual const int skip_loops() const override {
        return cs.screen_skip();
    }

    virtual const std::string to_string() override {
        return std::string("CmrScreen");
    }

    /**
     * @brief Sender side: take the FFT levels (the LED data is not used)
     */
    virtual bool process(const OutData& data, const int d_size, const double pwr_avg, const Levels& levels) override {
        if(is_has_job()) //the previous frame is still drawn
            return false;

        if(!is_ready())
            return false;

        if(is_skip_loop())
            return true;

        _levels.assign(levels.begin(), levels.end());
        {
            //set the flag under the lock so the worker cannot miss the notification
            std::lock_guard<std::mutex> lk(cv_m);
            set_busy(true);
        }
        cv.notify_one();
        return true;
    }

    static void worker(CmrScreen* p){
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Started");

        if(!p->sdl_init()){
            p->_failed = true;
            p->sdl_release();
            logger::log(logger::LLOG::ERROR, "screen", std::string(__func__) + " Finished. Screen is not available");
            return;
        }

        auto fn = [p]{return (p->is_stop_signal() || p->is_has_job());};
        for(;;){
            {
                //wake up regularly to handle window events even without data
                std::unique_lock<std::mutex> lk(p->cv_m);
                p->cv.wait_for(lk, std::chrono::milliseconds(50), fn);
            }

            if(p->is_stop_signal()){
                logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Stop signal detected");
                break;
            }

            p->handle_events();

            if(p->is_has_job()){
                auto tp_start = p->processing_start();
                p->process_data();
                p->set_busy(false);

                logger::log(logger::LLOG::DEBUG, "screen", std::string(__func__) + " Processed for (ms): " + p->processing_end(tp_start));
            }
        }

        p->sdl_release();
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Finished");
    }

    /**
     * @brief Update bar levels from the new data and draw a frame
     */
    virtual void process_data() override {
        const auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - _last_frame).count();
        if(dt > 0.5 || dt < 0) //first frame or a long pause
            dt = 0.0;
        _last_frame = now;

        double frame_max = -200.0;
        for(Bar& bar : _bars){
            float val = -200.0f;
            for(int i=bar.first; i<bar.last; i++){
                if(_levels[i] > val)
                    val = _levels[i];
            }
            bar.value = val;
            if(val > frame_max)
                frame_max = val;
        }

        //top of the scale follows loud parts at once and goes down slowly
        _top = std::max(std::max(frame_max, _min_top_db), _top - _top_fall_db*dt);
        const double bottom = _top - _range_db;

        for(Bar& bar : _bars){
            const double level = std::min(1.0, std::max(0.0, (bar.value - bottom)/_range_db));

            //bars jump up, fall smoothly
            bar.level = std::max(level, bar.level - _bar_fall*dt);

            //peak caps hold, then fall slower
            if(bar.level >= bar.peak){
                bar.peak = bar.level;
                bar.peak_hold = _peak_hold;
            }
            else if(bar.peak_hold > 0)
                bar.peak_hold -= dt;
            else
                bar.peak = std::max(0.0, bar.peak - _peak_fall*dt);
        }

        draw();
    }

private:
    struct Bar {
        int first = 0;      //first FFT coefficient
        int last = 0;       //after the last FFT coefficient
        uint32_t color = 0;
        float value = -200.0f;  //dBFS
        double level = 0.0; //0..1, shown height
        double peak = 0.0;  //0..1
        double peak_hold = 0.0;
    };

    static double coef_hz() {
        return FftProc::freq_per_coefficient();     //25 Hz
    }

    /**
     * @brief Bar ranges: the axis is split into sections (_sections), each with its own
     * number of bars, logarithmic inside the section and at least one coefficient per bar.
     * The coefficient 0 (DC) is not shown.
     */
    void build_bars(){
        const int max_coef = FftProc::levels_count()-1;
        int from = 0;   //last coefficient of the previous section

        for(const Section& sec : _sections){
            const int to = std::min(max_coef, static_cast<int>(std::lround(sec.to_hz/coef_hz())));
            if(to <= from)
                continue;

            //log steps narrower than one coefficient merge: add steps until the section has its bars
            std::vector<Bar> bars;
            for(int steps = sec.bars; steps <= (to - from); steps++){
                bars = make_bars(from, to, steps);
                if(static_cast<int>(bars.size()) >= sec.bars)
                    break;
            }

            _bars.insert(_bars.end(), bars.begin(), bars.end());
            from = to;
        }

        std::string ranges;
        for(const Bar& bar : _bars)
            ranges += " " + std::to_string(static_cast<int>(bar.first*coef_hz())) + "-" + std::to_string(static_cast<int>((bar.last-1)*coef_hz()));
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Bars: " + std::to_string(_bars.size()) + " Hz:" + ranges);
    }

    /**
     * @brief Bars for coefficients (from, to] with the given number of logarithmic steps
     */
    std::vector<Bar> make_bars(const int from, const int to, const int steps) const {
        std::vector<Bar> bars;
        const double b0 = std::max(1, from);

        int first = from + 1;
        for(int k=1; k<=steps && first <= to; k++){
            const double b = b0*std::pow(to/b0, static_cast<double>(k)/steps);
            const int last = std::min(to + 1, static_cast<int>(std::lround(b)) + 1);
            if(last <= first)
                continue;   //narrower than one coefficient, merge with the next one

            Bar bar;
            bar.first = first;
            bar.last = last;
            bar.color = bar_color(bar);
            bars.push_back(bar);
            first = last;
        }
        return bars;
    }

    /**
     * @brief Configured color or, for the palette, the HTML palette color of the bar center frequency
     */
    uint32_t bar_color(const Bar& bar) const {
        if(cs.screen_color() != ConsumerSettings::screen_palette)
            return static_cast<uint32_t>(cs.screen_color());

        const int center = static_cast<int>((bar.first + bar.last - 1)*coef_hz()/2);
        return ldata::colors_blocks_html[get_interval_by_freq(center)*ldata::pal_colors_per_block + 1];
    }

    bool sdl_init(){
        //keep our own SIGINT/SIGTERM handlers
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");

        if(SDL_Init(SDL_INIT_VIDEO) != 0){
            logger::log(logger::LLOG::ERROR, "screen", std::string(__func__) + " SDL_Init: " + SDL_GetError());
            return false;
        }

        //a desktop session gives a window, a text console (Pi, KMSDRM) the full screen
        const bool desktop = (std::getenv("DISPLAY") || std::getenv("WAYLAND_DISPLAY"));
        const Uint32 flags = (desktop ? SDL_WINDOW_RESIZABLE : SDL_WINDOW_FULLSCREEN_DESKTOP);

        _window = SDL_CreateWindow("cmusic", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, _width, _height, flags);
        if(!_window){
            logger::log(logger::LLOG::ERROR, "screen", std::string(__func__) + " SDL_CreateWindow: " + SDL_GetError());
            return false;
        }

        _renderer = SDL_CreateRenderer(_window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if(!_renderer){
            logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " No accelerated renderer: " + SDL_GetError() + ", using software");
            _renderer = SDL_CreateRenderer(_window, -1, SDL_RENDERER_SOFTWARE);
        }
        if(!_renderer){
            logger::log(logger::LLOG::ERROR, "screen", std::string(__func__) + " SDL_CreateRenderer: " + SDL_GetError());
            return false;
        }

        //draw in 1024x600 whatever the real mode is
        SDL_RenderSetLogicalSize(_renderer, _width, _height);
        if(!desktop)
            SDL_ShowCursor(SDL_DISABLE);

        SDL_RendererInfo info;
        SDL_GetRendererInfo(_renderer, &info);
        int w = 0, h = 0;
        SDL_GetRendererOutputSize(_renderer, &w, &h);
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Driver: " + SDL_GetCurrentVideoDriver() + " Renderer: " + info.name +
            " Output: " + std::to_string(w) + "x" + std::to_string(h) + (desktop ? " window" : " full screen"));

        _last_frame = std::chrono::steady_clock::now();
        draw();
        return true;
    }

    void sdl_release(){
        if(_renderer){
            SDL_DestroyRenderer(_renderer);
            _renderer = nullptr;
        }
        if(_window){
            SDL_DestroyWindow(_window);
            _window = nullptr;
        }
        SDL_Quit();
    }

    /**
     * @brief Closing the window, Esc or Q stop the daemon (as Ctrl-C)
     */
    void handle_events(){
        SDL_Event e;
        while(SDL_PollEvent(&e)){
            bool quit = (e.type == SDL_QUIT);
            if(e.type == SDL_KEYDOWN && (e.key.keysym.sym == SDLK_ESCAPE || e.key.keysym.sym == SDLK_q))
                quit = true;

            if(quit && !_quit_sent){
                logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Quit requested from the screen");
                _quit_sent = true;
                kill(getpid(), SIGINT);
            }
        }
    }

    static void set_color(SDL_Renderer* r, const uint32_t rgb){
        SDL_SetRenderDrawColor(r, (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 0xFF);
    }

    /*
     * Layout
     */
    double slot() const { return static_cast<double>(_width - 2*_margin) / _bars.size(); }   //fractional: bars fill the width
    int bar_x(const double i) const { return _margin + static_cast<int>(std::lround(i*slot())); }
    int bottom() const { return _height - _axis_height; }

    /**
     * @brief X position of a frequency on the axis (follows the bar ranges)
     */
    int x_of_freq(const double hz) const {
        const double coef = hz/coef_hz();
        for(size_t i=0; i<_bars.size(); i++){
            const Bar& bar = _bars[i];
            if(coef < bar.last - 0.5 || i == _bars.size()-1){
                const double frac = std::min(1.0, std::max(0.0, (coef - (bar.first - 0.5))/(bar.last - bar.first)));
                return bar_x(i + frac);
            }
        }
        return bar_x(0);
    }

    void draw(){
        set_color(_renderer, _background);
        SDL_RenderClear(_renderer);

        if(!_bars.empty()){
            const int n = static_cast<int>(_bars.size());
            const int area_h = bottom() - _margin;
            const int gap = (slot() >= 6.0 ? 2 : 1);

            draw_axis();

            for(int i=0; i<n; i++){
                const Bar& bar = _bars[i];
                const int x = bar_x(i);
                const int w = std::max(1, bar_x(i+1) - x - gap);

                const int h = static_cast<int>(bar.level*area_h);
                if(h > 0){
                    set_color(_renderer, bar.color);
                    SDL_Rect rc = {x, bottom() - h, w, h};
                    SDL_RenderFillRect(_renderer, &rc);
                }

                const int ph = static_cast<int>(bar.peak*area_h);
                if(ph > 0){
                    set_color(_renderer, lighter(bar.color));
                    SDL_Rect rc = {x, bottom() - ph - _peak_size, w, _peak_size};
                    SDL_RenderFillRect(_renderer, &rc);
                }
            }
        }

        SDL_RenderPresent(_renderer);
    }

    /**
     * @brief Base line, grid lines and Hz labels
     */
    void draw_axis(){
        set_color(_renderer, _axis_color);
        SDL_Rect base = {bar_x(0), bottom() + 2, bar_x(_bars.size()) - bar_x(0), 2};
        SDL_RenderFillRect(_renderer, &base);

        static const std::pair<int, const char*> marks[] = {
            {50, "50"}, {100, "100"}, {200, "200"}, {500, "500"},
            {1000, "1k"}, {2000, "2k"}, {5000, "5k"}, {10000, "10k"}, {20000, "20k"}
        };

        //labels are placed from the right; a label that would touch an already placed one is left out
        set_color(_renderer, _label_color);
        draw_text(2, bottom() + 12, "Hz");
        int free_right = _width + _label_space;

        for(auto it = std::rbegin(marks); it != std::rend(marks); ++it){
            const auto& mark = *it;
            const int x = x_of_freq(mark.first);

            set_color(_renderer, _grid_color);
            SDL_Rect grid = {x, _margin, 1, bottom() - _margin};
            SDL_RenderFillRect(_renderer, &grid);

            set_color(_renderer, _axis_color);
            SDL_Rect tick = {x, bottom() + 4, 1, 5};
            SDL_RenderFillRect(_renderer, &tick);

            //centered under the tick, kept inside the screen
            const int tw = text_width(mark.second);
            const int tx = std::min(_width - 2 - tw, std::max(2, x - tw/2));
            if(tx + tw + _label_space <= free_right && tx >= 2 + text_width("Hz") + _label_space){
                set_color(_renderer, _label_color);
                draw_text(tx, bottom() + 12, mark.second);
                free_right = tx;
            }
        }
    }

    /*
     * Tiny 3x5 bitmap font for the axis labels (digits, k, H, z)
     */
    static const uint8_t* glyph(const char c){
        static const uint8_t digits[10][5] = {
            {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
            {7,4,7,1,7}, {7,4,7,5,7}, {7,1,1,1,1}, {7,5,7,5,7}, {7,5,7,1,7}
        };
        static const uint8_t k[5] = {4,5,6,5,5};
        static const uint8_t H[5] = {5,5,7,5,5};
        static const uint8_t z[5] = {0,7,1,2,7};

        if(c >= '0' && c <= '9') return digits[c - '0'];
        if(c == 'k') return k;
        if(c == 'H') return H;
        if(c == 'z') return z;
        return nullptr;
    }

    static int text_width(const char* text){
        const int len = static_cast<int>(std::strlen(text));
        return (len > 0 ? len*4*_font_scale - _font_scale : 0);
    }

    void draw_text(int x, const int y, const char* text){
        for(const char* c = text; *c; c++, x += 4*_font_scale){
            const uint8_t* g = glyph(*c);
            if(!g)
                continue;
            for(int row=0; row<5; row++)
                for(int col=0; col<3; col++)
                    if(g[row] & (4 >> col)){
                        SDL_Rect px = {x + col*_font_scale, y + row*_font_scale, _font_scale, _font_scale};
                        SDL_RenderFillRect(_renderer, &px);
                    }
        }
    }

    static uint32_t lighter(const uint32_t rgb){
        auto ch = [rgb](int shift){ const uint32_t c = (rgb >> shift) & 0xFF; return (c + (0xFF - c)/2) << shift; };
        return ch(16) | ch(8) | ch(0);
    }

    static std::string hex(const int32_t rgb){
        char buff[16];
        std::snprintf(buff, sizeof(buff), "%06X", static_cast<unsigned>(rgb));
        return buff;
    }

    SDL_Window* _window = nullptr;
    SDL_Renderer* _renderer = nullptr;
    std::atomic_bool _failed{false};   //read by the sender thread (is_ready)
    bool _quit_sent = false;

    Levels _levels;     //copy of the FFT levels, owned by the worker while busy
    std::vector<Bar> _bars;
    double _top = -40.0;
    std::chrono::steady_clock::time_point _last_frame;

    static constexpr int _width = 1024;
    static constexpr int _height = 600;
    static constexpr int _margin = 16;
    static constexpr int _axis_height = 36;     //base line, ticks and labels
    static constexpr int _peak_size = 4;
    static constexpr int _label_space = 6;      //minimal distance between two labels
    static constexpr int _font_scale = 2;       //3x5 font -> 6x10 pixels
    //axis sections: up to Hz, number of bars (128 bars in all)
    struct Section {
        double to_hz;
        int bars;
    };
    static constexpr Section _sections[] = {
        {1000.0,  20},
        {2500.0,  37},
        {8000.0,  44},
        {20000.0, 27}
    };

    static constexpr double _range_db = 60.0;   //full bar height
    static constexpr double _min_top_db = -40.0;//top of the scale is never lower: silence stays low
    static constexpr double _top_fall_db = 3.0; //dB per second
    static constexpr double _bar_fall = 1.5;    //full height per second
    static constexpr double _peak_fall = 0.5;
    static constexpr double _peak_hold = 0.4;   //seconds

    static constexpr uint32_t _background = 0x101014;
    static constexpr uint32_t _axis_color = 0x505058;
    static constexpr uint32_t _grid_color = 0x1C1C24;
    static constexpr uint32_t _label_color = 0x9090A0;
};

} //namespace

#endif
