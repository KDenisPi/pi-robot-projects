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
#include <mutex>
#include <unistd.h>

#include <SDL.h>

#include "logger.h"
#include "consumer.h"
#include "colors.h"
#include "fft_processor.h"
#include "screen_ranges.h"

namespace cmusic {

/**
 * @brief Screen consumer
 *
 * Input: the raw samples (samples()); the screen has its own FFT with a Hann window, the LED data is not used.
 * (The main FFT has no window: a loud low tone leaks over the whole spectrum, fine for LEDs, not for bars.)
 * Output: bars for one frequency interval (screen_ranges.h), switched on the fly by keys.
 * "full": a logarithmic axis 0 - 20 kHz in sections; the low end has one coefficient (25 Hz) per bar.
 * Other intervals: a linear axis, one coefficient per bar (merged only if there are more than _max_bars).
 * The FFT length is 1 chunk (25 Hz per coefficient), narrow intervals use several chunks for a finer step.
 * A bar shows the strongest coefficient in its range.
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

        //sample history for the longer FFTs; the plans are made here, before the sender thread runs
        //(the FFTW planner is not thread safe, fftw_execute is)
        int max_window = 1;
        for(const ScreenRange& r : screen_ranges)
            max_window = std::max(max_window, r.window);
        _hist.assign(max_window*FftProc::chunk_size(), 0.0);

        for(const ScreenRange& r : screen_ranges){
            if(!find_wfft(r.window))
                add_wfft(r.window);
        }

        set_range((params.screen_range() >= 0 && params.screen_range() < screen_ranges_count) ? params.screen_range() : 0);
    }

    virtual ~CmrScreen() {
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__));
        for(WinFft& w : _wffts){
            fftw_destroy_plan(w.plan);
            fftw_free(w.in);
            fftw_free(w.out);
        }
    }

    /**
     * @brief Sender side, every chunk: keep the last samples for the screen FFT
     */
    virtual void samples(const double* data, const int size) override {
        std::lock_guard<std::mutex> lk(_hist_m);
        const int hsize = static_cast<int>(_hist.size());
        for(int i=0; i<size; i++){
            _hist[_hist_pos] = data[i];
            _hist_pos = (_hist_pos + 1) % hsize;
        }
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
     * @brief Sender side: start a frame (the samples came with samples(), the LED data is not used)
     */
    virtual bool process(const OutData& data, const int d_size, const double pwr_avg, const Levels& levels) override {
        if(is_has_job()) //the previous frame is still drawn
            return false;

        if(!is_ready())
            return false;

        if(is_skip_loop())
            return true;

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

        compute_wfft(*_wfft);
        const Levels* levels = &_wlevels;

        double frame_max = -200.0;
        for(Bar& bar : _bars){
            float val = -200.0f;
            for(int i=bar.first; i<bar.last; i++){
                if((*levels)[i] > val)
                    val = (*levels)[i];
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

    /**
     * @brief The screen's own FFT over the last `window` chunks
     */
    struct WinFft {
        int window = 0;     //chunks
        int n = 0;          //samples
        double* in = nullptr;
        fftw_complex* out = nullptr;
        fftw_plan plan = nullptr;
        std::vector<double> hann;
        double full_scale_db = 0.0;   //level of a full scale sine
    };

    void add_wfft(const int window){
        WinFft w;
        w.window = window;
        w.n = window*FftProc::chunk_size();
        w.in = static_cast<double*>(fftw_malloc(sizeof(double)*w.n));
        w.out = static_cast<fftw_complex*>(fftw_malloc(sizeof(fftw_complex)*(w.n/2 + 1)));
        w.plan = fftw_plan_dft_r2c_1d(w.n, w.in, w.out, FFTW_ESTIMATE);

        double sum = 0.0;
        w.hann.resize(w.n);
        for(int i=0; i<w.n; i++){
            w.hann[i] = 0.5 - 0.5*std::cos(2*M_PI*i/w.n);
            sum += w.hann[i];
        }
        //a sine of amplitude A gives |X| = A*sum(window)/2
        w.full_scale_db = 20*std::log10(sum/2);

        _wffts.push_back(w);
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " FFT: " + std::to_string(w.n) + " samples (" +
            std::to_string(window*FftProc::chunk_interval()) + " ms)");
    }

    const WinFft* find_wfft(const int window) const {
        for(const WinFft& w : _wffts){
            if(w.window == window)
                return &w;
        }
        return nullptr;
    }

    void compute_wfft(const WinFft& w){
        {
            //the last w.n samples, oldest first
            std::lock_guard<std::mutex> lk(_hist_m);
            const int hsize = static_cast<int>(_hist.size());
            const int start = (_hist_pos - w.n + hsize) % hsize;
            for(int i=0; i<w.n; i++)
                w.in[i] = _hist[(start + i) % hsize]*w.hann[i];
        }

        fftw_execute(w.plan);

        _wlevels.resize(w.n/2);
        for(int j=0; j<w.n/2; j++){
            const double pw = w.out[j][0]*w.out[j][0] + w.out[j][1]*w.out[j][1];
            _wlevels[j] = (pw > 0 ? static_cast<float>(10*std::log10(pw) - w.full_scale_db) : -200.0f);
        }
    }

    /**
     * @brief Show the interval screen_ranges[idx] (worker thread, or the constructor)
     */
    void set_range(const int idx){
        _range = idx;
        const ScreenRange& r = screen_ranges[idx];
        _wfft = find_wfft(r.window);
        _coef_hz = static_cast<double>(FftProc::freq_per_coefficient())/r.window;
        _max_coef = _wfft->n/2 - 1;

        _bars.clear();
        if(r.full)
            build_bars();
        else
            build_linear_bars(r.from_hz, r.to_hz);

        //the scale follows the new interval at once
        _top = _min_top_db;
        _title = title();

        //bar ranges only if they are not one coefficient each
        std::string ranges;
        if(_per_bar != 1){
            ranges = " Hz:";
            for(const Bar& bar : _bars)
                ranges += " " + hz_str((bar.first)*_coef_hz) + "-" + hz_str((bar.last-1)*_coef_hz);
        }
        logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " " + _title + " Bars: " + std::to_string(_bars.size()) + ranges);
    }

    /**
     * @brief Linear bars for from_hz..to_hz: one coefficient per bar, merged if there are more than _max_bars
     */
    void build_linear_bars(const int from_hz, const int to_hz){
        const int first = std::max(1, static_cast<int>(std::ceil(from_hz/_coef_hz)));
        const int last = std::min(_max_coef, static_cast<int>(std::floor(to_hz/_coef_hz)));
        if(last < first)
            return;

        _per_bar = (last - first + _max_bars) / _max_bars;   //ceil((last-first+1)/_max_bars)
        for(int b=first; b<=last; b+=_per_bar){
            Bar bar;
            bar.first = b;
            bar.last = std::min(b + _per_bar, last + 1);
            bar.color = bar_color(bar);
            _bars.push_back(bar);
        }
    }

    /**
     * @brief Bar ranges for "full": the axis is split into sections (_sections), each with its own
     * number of bars, logarithmic inside the section and at least one coefficient per bar.
     * The coefficient 0 (DC) is not shown.
     */
    void build_bars(){
        const int max_coef = _max_coef;
        int from = 0;   //last coefficient of the previous section
        _per_bar = 0;   //differs from bar to bar

        for(const Section& sec : _sections){
            const int to = std::min(max_coef, static_cast<int>(std::lround(sec.to_hz/_coef_hz)));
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
    }

    /**
     * @brief "VOICE 50-350 Hz  6.25 Hz/BAR"
     */
    std::string title() const {
        const ScreenRange& r = screen_ranges[_range];
        std::string name(r.name);
        for(char& c : name)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

        std::string text = name + "  " + std::to_string(r.from_hz) + "-" + std::to_string(r.to_hz) + " Hz";
        if(_per_bar > 0)
            text += "  " + hz_str(_per_bar*_coef_hz) + " Hz/BAR";
        return text;
    }

    static std::string hz_str(const double hz){
        char buff[32];
        std::snprintf(buff, sizeof(buff), "%g", hz);
        return buff;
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

        const int center = static_cast<int>((bar.first + bar.last - 1)*_coef_hz/2);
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
     * @brief Closing the window, Esc or Q stop the daemon (as Ctrl-C).
     * Keys 1..N select an interval, Right/Tab - the next one, Left/Shift+Tab - the previous one.
     */
    void handle_events(){
        SDL_Event e;
        while(SDL_PollEvent(&e)){
            bool quit = (e.type == SDL_QUIT);
            if(e.type == SDL_KEYDOWN){
                const SDL_Keycode key = e.key.keysym.sym;
                if(key == SDLK_ESCAPE || key == SDLK_q)
                    quit = true;
                else
                    range_key(e.key.keysym, (e.key.keysym.mod & KMOD_SHIFT) != 0);
            }

            if(quit && !_quit_sent){
                logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Quit requested from the screen");
                _quit_sent = true;
                kill(getpid(), SIGINT);
            }
        }
    }

    /**
     * @brief Digits are taken by the physical key (scancode): the key code depends on the keyboard
     * layout (on the console SDL uses the console keymap), the scancode does not.
     * The key pad digits work with Num Lock on and off.
     */
    void range_key(const SDL_Keysym& keysym, const bool shift){
        const SDL_Keycode key = keysym.sym;
        const SDL_Scancode sc = keysym.scancode;
        int idx = -1;
        if(sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9)
            idx = sc - SDL_SCANCODE_1;
        else if(sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9)
            idx = sc - SDL_SCANCODE_KP_1;
        else if(key >= SDLK_1 && key <= SDLK_9)
            idx = key - SDLK_1;
        else if(key == SDLK_RIGHT || sc == SDL_SCANCODE_RIGHT || (key == SDLK_TAB && !shift))
            idx = (_range + 1) % screen_ranges_count;
        else if(key == SDLK_LEFT || sc == SDL_SCANCODE_LEFT || (key == SDLK_TAB && shift))
            idx = (_range + screen_ranges_count - 1) % screen_ranges_count;
        else{
            //not a control key: log it, helps when a keyboard or layout sends something unexpected
            logger::log(logger::LLOG::INFO, "screen", std::string(__func__) + " Key not used: code " + std::to_string(key) +
                " scancode " + std::to_string(sc) + " (" + SDL_GetScancodeName(sc) + ")");
        }

        if(idx >= 0 && idx < screen_ranges_count && idx != _range){
            set_range(idx);
            _last_frame = std::chrono::steady_clock::now();
            draw();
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
    int area_top() const { return _title_height; }      //bars start below the title

    /**
     * @brief X position of a frequency on the axis (follows the bar ranges)
     */
    int x_of_freq(const double hz) const {
        const double coef = hz/_coef_hz;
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

        set_color(_renderer, _label_color);
        draw_text(_margin, 3, _title.c_str());

        if(!_bars.empty()){
            const int n = static_cast<int>(_bars.size());
            const int area_h = bottom() - area_top() - _peak_size;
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

        const std::vector<int> marks = axis_marks();

        //labels are placed from the right; a label that would touch an already placed one is left out
        set_color(_renderer, _label_color);
        draw_text(2, bottom() + 12, "Hz");
        int free_right = _width + _label_space;

        for(auto it = marks.rbegin(); it != marks.rend(); ++it){
            const int x = x_of_freq(*it);
            const std::string label = mark_label(*it);

            set_color(_renderer, _grid_color);
            SDL_Rect grid = {x, area_top(), 1, bottom() - area_top()};
            SDL_RenderFillRect(_renderer, &grid);

            set_color(_renderer, _axis_color);
            SDL_Rect tick = {x, bottom() + 4, 1, 5};
            SDL_RenderFillRect(_renderer, &tick);

            //centered under the tick, kept inside the screen
            const int tw = text_width(label.c_str());
            const int tx = std::min(_width - 2 - tw, std::max(2, x - tw/2));
            if(tx + tw + _label_space <= free_right && tx >= 2 + text_width("Hz") + _label_space){
                set_color(_renderer, _label_color);
                draw_text(tx, bottom() + 12, label.c_str());
                free_right = tx;
            }
        }
    }

    /**
     * @brief Axis marks (Hz): fixed log marks for "full", a round linear step otherwise
     */
    std::vector<int> axis_marks() const {
        const ScreenRange& r = screen_ranges[_range];
        if(r.full)
            return {50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000};

        static const int steps[] = {10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000};
        int step = steps[std::size(steps)-1];
        for(const int s : steps){
            if((r.to_hz - r.from_hz)/s <= _max_marks){
                step = s;
                break;
            }
        }

        std::vector<int> marks;
        for(int hz = ((r.from_hz + step - 1)/step)*step; hz <= r.to_hz; hz += step)
            marks.push_back(hz);
        return marks;
    }

    static std::string mark_label(const int hz){
        return (hz >= 1000 && hz%1000 == 0 ? std::to_string(hz/1000) + "k" : std::to_string(hz));
    }

    /*
     * Tiny 3x5 bitmap font: digits, A-Z, k, z, '-', '.', '/' (bits: 4 - left, 1 - right column)
     */
    static const uint8_t* glyph(const char c){
        static const uint8_t digits[10][5] = {
            {7,5,5,5,7}, {2,6,2,2,7}, {7,1,7,4,7}, {7,1,7,1,7}, {5,5,7,1,1},
            {7,4,7,1,7}, {7,4,7,5,7}, {7,1,1,1,1}, {7,5,7,5,7}, {7,5,7,1,7}
        };
        static const uint8_t letters[26][5] = {
            {2,5,7,5,5}, {6,5,6,5,6}, {3,4,4,4,3}, {6,5,5,5,6}, {7,4,6,4,7}, //A-E
            {7,4,6,4,4}, {3,4,5,5,3}, {5,5,7,5,5}, {7,2,2,2,7}, {1,1,1,5,2}, //F-J
            {5,5,6,5,5}, {4,4,4,4,7}, {5,7,7,5,5}, {6,5,5,5,5}, {2,5,5,5,2}, //K-O
            {6,5,6,4,4}, {2,5,5,6,3}, {6,5,6,5,5}, {3,4,2,1,6}, {7,2,2,2,2}, //P-T
            {5,5,5,5,7}, {5,5,5,5,2}, {5,5,7,7,5}, {5,5,2,5,5}, {5,5,2,2,2}, //U-Y
            {7,1,2,4,7}                                                      //Z
        };
        static const uint8_t k[5] = {4,5,6,5,5};
        static const uint8_t z[5] = {0,7,1,2,7};
        static const uint8_t minus[5] = {0,0,7,0,0};
        static const uint8_t dot[5] = {0,0,0,0,2};
        static const uint8_t slash[5] = {1,1,2,4,4};

        if(c >= '0' && c <= '9') return digits[c - '0'];
        if(c >= 'A' && c <= 'Z') return letters[c - 'A'];
        if(c == 'k') return k;
        if(c == 'z') return z;
        if(c == '-') return minus;
        if(c == '.') return dot;
        if(c == '/') return slash;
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

    Levels _wlevels;    //levels of the screen's own FFT (worker)
    std::vector<WinFft> _wffts;
    const WinFft* _wfft = nullptr;  //FFT of the current interval

    std::vector<double> _hist;      //last samples, ring buffer
    int _hist_pos = 0;              //next write position
    std::mutex _hist_m;

    int _range = 0;                 //index in screen_ranges
    double _coef_hz = FftProc::freq_per_coefficient();  //Hz per coefficient of the current FFT
    int _max_coef = FftProc::levels_count() - 1;
    int _per_bar = 1;               //coefficients per bar (linear axis), 0 - variable (full)
    std::string _title;

    std::vector<Bar> _bars;
    double _top = -40.0;
    std::chrono::steady_clock::time_point _last_frame;

    static constexpr int _width = 1024;
    static constexpr int _height = 600;
    static constexpr int _margin = 16;
    static constexpr int _axis_height = 36;     //base line, ticks and labels
    static constexpr int _title_height = 18;    //interval name above the bars
    static constexpr int _peak_size = 4;
    static constexpr int _label_space = 6;      //minimal distance between two labels
    static constexpr int _font_scale = 2;       //3x5 font -> 6x10 pixels
    static constexpr int _max_bars = 256;       //linear axis: about 4 pixels per bar
    static constexpr int _max_marks = 8;        //linear axis: marks at most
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
