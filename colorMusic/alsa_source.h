/**
 * @file alsa_source.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief ALSA capture source: reads S16_LE mono/stereo, delivers float mono samples
 * @version 0.1
 * @date 2026-12-22
 *
 * @copyright Copyright (c) 2026
 *
 */

#ifndef CMUSIC_ALSA_SOURCE
#define CMUSIC_ALSA_SOURCE

#include <string>
#include <vector>
#include <functional>
#include <thread>
#include <chrono>
#include <cerrno>
#include <cstdint>

#include <alsa/asoundlib.h>

#include "logger.h"

namespace cmusic {

/**
 * @brief Capture from an ALSA device (e.g. Behringer UCA202: hw:CARD=CODEC,DEV=0).
 *
 * - The device is opened non-blocking and polled with a short timeout, so a stop
 *   request is noticed within ~200 ms regardless of signal handler flags.
 * - Overruns (-EPIPE) and suspend (-ESTRPIPE) are recovered with snd_pcm_recover().
 * - Any other error (e.g. -ENODEV after USB unplug), or no data for too long,
 *   closes the device; it is reopened once per second until it is back or stop is requested.
 * - Samples are converted to float mono in [-1.0, 1.0): stereo is averaged (L+R)/2.
 */
class AlsaSource {
public:
    using StopCheck = std::function<bool()>;

    AlsaSource(const std::string& device, const unsigned int channels, const unsigned int rate,
               const snd_pcm_uframes_t period_frames = 441, const unsigned int periods = 8)
        : _device(device), _channels(channels), _rate(rate), _period(period_frames), _periods(periods) {
        logger::log(logger::LLOG::INFO, "alsa", std::string(__func__) + " Device: " + _device +
            " Channels: " + std::to_string(_channels) + " Rate: " + std::to_string(_rate));
    }

    virtual ~AlsaSource(){
        close();
    }

    AlsaSource(const AlsaSource&) = delete;
    AlsaSource& operator=(const AlsaSource&) = delete;

    /**
     * @brief Fill dst with n mono samples. Blocks until the chunk is complete.
     *
     * A chunk interrupted by an overrun or by a device loss is discarded and filled again
     * from the beginning, so every delivered chunk is continuous audio.
     *
     * @return false only if stop was requested
     */
    template<typename T>
    bool read_chunk(T* dst, const int n, const StopCheck& stop){
        if(_buff.size() < static_cast<size_t>(n) * _channels){
            _buff.resize(static_cast<size_t>(n) * _channels);
        }

        int filled = 0;
        int idle_ms = 0;
        while(filled < n){
            if(stop()){
                return false;
            }

            if(_pcm == nullptr){
                if(!reopen(stop)){
                    return false;
                }
                filled = 0;
                idle_ms = 0;
            }

            const int wres = snd_pcm_wait(_pcm, _wait_ms);
            if(wres == 0){ //timeout, no data
                idle_ms += _wait_ms;
                if(idle_ms >= _max_idle_ms){
                    logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " No data for " +
                        std::to_string(idle_ms) + " ms, reopening device");
                    close();
                }
                continue;
            }
            if(wres < 0){
                if(!recover(wres)){
                    close();
                }
                filled = 0;
                continue;
            }

            const snd_pcm_sframes_t frames = snd_pcm_readi(_pcm, _buff.data(), n - filled);
            if(frames == -EAGAIN){
                continue;
            }
            if(frames < 0){
                if(!recover(static_cast<int>(frames))){
                    close();
                }
                filled = 0;
                continue;
            }

            idle_ms = 0;
            const int16_t* src = _buff.data();
            if(_channels == 1){
                for(snd_pcm_sframes_t i = 0; i < frames; i++){
                    dst[filled + i] = static_cast<T>(src[i]) / static_cast<T>(32768.0);
                }
            }
            else{
                for(snd_pcm_sframes_t i = 0; i < frames; i++){
                    const int sum = static_cast<int>(src[2*i]) + static_cast<int>(src[2*i + 1]);
                    dst[filled + i] = static_cast<T>(sum) / static_cast<T>(65536.0);
                }
            }
            filled += static_cast<int>(frames);
        }

        _chunks++;
        return true;
    }

    const uint64_t chunks() const { return _chunks; }
    const uint64_t overruns() const { return _overruns; }
    const uint64_t reopens() const { return _reopens; }
    const std::string& device() const { return _device; }

private:
    /**
     * @brief Open and configure the device. Logs the reason on failure.
     */
    bool open(const bool log_errors){
        int err = snd_pcm_open(&_pcm, _device.c_str(), SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
        if(err < 0){
            _pcm = nullptr;
            if(log_errors){
                logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " Cannot open " + _device + ": " + snd_strerror(err));
            }
            return false;
        }

        snd_pcm_hw_params_t* hw = nullptr;
        snd_pcm_hw_params_alloca(&hw);

        unsigned int rate = _rate;
        snd_pcm_uframes_t period = _period;
        snd_pcm_uframes_t buffer = _period * _periods;
        const char* step = "";

        if((err = snd_pcm_hw_params_any(_pcm, hw)) < 0){ step = "hw_params_any"; }
        else if((err = snd_pcm_hw_params_set_access(_pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0){ step = "set_access"; }
        else if((err = snd_pcm_hw_params_set_format(_pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0){ step = "set_format S16_LE"; }
        else if((err = snd_pcm_hw_params_set_channels(_pcm, hw, _channels)) < 0){ step = "set_channels"; }
        else if((err = snd_pcm_hw_params_set_rate_near(_pcm, hw, &rate, nullptr)) < 0){ step = "set_rate"; }
        else if(rate != _rate){ err = -EINVAL; step = "rate not supported exactly"; }
        else if((err = snd_pcm_hw_params_set_period_size_near(_pcm, hw, &period, nullptr)) < 0){ step = "set_period_size"; }
        else if((err = snd_pcm_hw_params_set_buffer_size_near(_pcm, hw, &buffer)) < 0){ step = "set_buffer_size"; }
        else if((err = snd_pcm_hw_params(_pcm, hw)) < 0){ step = "hw_params"; }
        else if((err = snd_pcm_start(_pcm)) < 0){ step = "start"; }

        if(err < 0){
            //configuration errors are permanent for this device: always log them
            logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " " + _device + " " + step +
                ": " + snd_strerror(err) + " (rate " + std::to_string(rate) + ")");
            snd_pcm_close(_pcm);
            _pcm = nullptr;
            return false;
        }

        logger::log(logger::LLOG::INFO, "alsa", std::string(__func__) + " Opened " + _device +
            " rate: " + std::to_string(rate) + " channels: " + std::to_string(_channels) +
            " period: " + std::to_string(period) + " buffer: " + std::to_string(buffer) + " frames");
        return true;
    }

    void close(){
        if(_pcm != nullptr){
            snd_pcm_close(_pcm);
            _pcm = nullptr;
        }
    }

    /**
     * @brief Open the device, retrying once per second until success or stop.
     *
     * @return false if stop was requested
     */
    bool reopen(const StopCheck& stop){
        int attempt = 0;
        while(!stop()){
            //log the first failure and then every 30th, to avoid flooding the log
            if(open(attempt % 30 == 0)){
                if(_opened_once){
                    _reopens++;
                    logger::log(logger::LLOG::INFO, "alsa", std::string(__func__) + " Device is back after " +
                        std::to_string(attempt) + " retries. Reopens: " + std::to_string(_reopens));
                }
                _opened_once = true;
                return true;
            }
            attempt++;

            for(int i = 0; i < 10 && !stop(); i++){
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        return false;
    }

    /**
     * @brief Try to recover the stream after an error
     *
     * @return false if the device must be closed and reopened
     */
    bool recover(const int err){
        if(err == -EPIPE){
            _overruns++;
            logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " Overrun. Total: " + std::to_string(_overruns));
        }
        else{
            logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " Error: " + snd_strerror(err));
        }

        const int res = snd_pcm_recover(_pcm, err, 1);
        if(res < 0){
            logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " Cannot recover: " + snd_strerror(res) + ", reopening device");
            return false;
        }

        if(snd_pcm_state(_pcm) == SND_PCM_STATE_PREPARED){
            const int sres = snd_pcm_start(_pcm);
            if(sres < 0){
                logger::log(logger::LLOG::ERROR, "alsa", std::string(__func__) + " Cannot restart: " + snd_strerror(sres));
                return false;
            }
        }
        return true;
    }

    std::string _device;
    unsigned int _channels;
    unsigned int _rate;
    snd_pcm_uframes_t _period;
    unsigned int _periods;

    snd_pcm_t* _pcm = nullptr;
    std::vector<int16_t> _buff;
    bool _opened_once = false;

    uint64_t _chunks = 0;
    uint64_t _overruns = 0;
    uint64_t _reopens = 0;

    static const int _wait_ms = 200;
    static const int _max_idle_ms = 2000;
};

}//namespace

#endif
