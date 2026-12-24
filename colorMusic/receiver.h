/**
 * @file receiver.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief
 * @version 0.1
 * @date 2022-11-04
 *
 * @copyright Copyright (c) 2022
 *
 */

#ifndef CMUSIC_RECEIVER
#define CMUSIC_RECEIVER

#include <string>
#include <sys/select.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <sys/time.h>

#include <math.h>
#include <time.h>
#include <chrono>
#include <ctime>
#include <thread>
#include <memory>

#include "Threaded.h"
#include "cmusicdata.h"
#include "colors.h"
#include "fft_processor.h"
#include "alsa_source.h"
#include "recorder.h"

namespace cmusic {

/**
 * @brief Where the audio comes from
 *
 * Alsa  - capture directly from an ALSA device (default, Behringer UCA202)
 * Stdin - raw FLOAT_LE mono samples on stdin (e.g. piped from arecord)
 * File  - raw FLOAT_LE mono samples from a file, played back in real time
 */
struct InputSettings {
    enum class Source { Alsa, Stdin, File };

    Source source = Source::Alsa;
    std::string filename;
    std::string device = "hw:CARD=CODEC,DEV=0";
    unsigned int channels = 2;
    std::string record; //record received samples to this file (raw FLOAT_LE mono), empty - off

    const std::string to_string() const {
        const std::string rec = (record.empty() ? "" : " record: " + record);
        switch(source){
            case Source::Alsa:  return "ALSA device: " + device + " channels: " + std::to_string(channels) + rec;
            case Source::Stdin: return "stdin" + rec;
            case Source::File:  return "file: " + filename + rec;
        }
        return "unknown";
    }
};

class Receiver : public piutils::Threaded {
public:
    /**
     * @brief Construct a new Receiver object
     *
     * @param data
     * @param filename
     */
    Receiver(const CrossDataPtr& data, const InputSettings& input) : _data(data), _input(input) {
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__) + " Source: " + input.to_string());

        if(!input.record.empty()){
            _recorder = std::make_unique<Recorder>(input.record);
        }

        if(is_alsa()){
            _alsa = std::make_unique<AlsaSource>(input.device, input.channels, FftProc::freq());
            return;
        }

        _fd = (if_stdin() ? dup(STDIN_FILENO) : open(input.filename.c_str(), O_RDONLY|O_SYNC));
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__) + " Source FD: " + std::to_string(_fd));

        std::cout << "File descriptor: " << _fd << std::endl;
    }

    /**
     * @brief Destroy the Receiver object
     *
     */
    virtual ~Receiver(){
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__));

        if(_fd>=0){
            close(_fd);
            _fd = -1;
        }
    }

    /**
     * @brief
     *
     * @return true
     * @return false
     */
    bool start(){
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__));
        return piutils::Threaded::start<Receiver>(this);
    }

    /**
     * @brief
     *
     */
    void stop(){
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__));
        piutils::Threaded::stop();
    }

    /**
     * @brief
     *
     */
    void wait(){
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__));
        piutils::Threaded::wait();
    }

    /**
     * @brief
     *
     */
    using fload = union {
        float fl;
        uint8_t ch[sizeof(float)];
    };

    /**
     * @brief Worker
     *
     * @param p
     */
    static void worker(Receiver* p){
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__) + " Started: " + std::to_string(p->fd()));

        if(!p->is_ready()){
            logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " Finished. Wrong file descriptior.");
            return;
        }

        if(!p->check_source()){
            logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " Finished. Source is not ready");
            return;
        }

        if(p->_recorder && !p->_recorder->start()){
            logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " Finished. Cannot start recording");
            return;
        }

        fload buff;
        bool success = true;
        std::chrono::time_point<std::chrono::system_clock> tp_start, tp_end;

        while(!p->is_stop_signal()){

            p->_data->clear_write_buffer();
            auto rdata = p->_data->write_buffer();

            tp_start = std::chrono::system_clock::now();

            if(p->is_alsa()){
                //blocks until the chunk is complete; recovers from overruns and device loss itself
                if(!p->_alsa->read_chunk(rdata.get(), FftProc::chunk_size(), [p](){ return p->is_stop_signal(); })){
                    break; //stop requested
                }

                if(p->_recorder)
                    p->_recorder->push(rdata.get(), FftProc::chunk_size());

                p->_data->publish();

                //heartbeat: stability statistics once per minute
                if(p->_alsa->chunks() % p->heartbeat_chunks() == 0){
                    logger::log(logger::LLOG::INFO, "recv", std::string(__func__) + " Chunks: " + std::to_string(p->_alsa->chunks()) +
                        " Overruns: " + std::to_string(p->_alsa->overruns()) + " Reopens: " + std::to_string(p->_alsa->reopens()) +
                        (p->_recorder ? " Recorded: " + std::to_string(p->_recorder->written()) + " Dropped: " + std::to_string(p->_recorder->dropped()) : ""));
                }
                continue;
            }

            for(int i=0; i < FftProc::chunk_size(); i++){
                //read the whole float value, short reads are possible on pipes
                size_t total = 0;
                while(total < sizeof(buff.fl)){
                    const ssize_t read_bytes = read(p->fd(), buff.ch + total, sizeof(buff.fl) - total);
                    if(read_bytes==0){ //EOF
                        logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " Unexpected EOF");
                        success = false;
                        break;
                    }
                    else if(read_bytes<0){
                        if(errno == EINTR){
                            if(p->is_stop_signal()){
                                success = false;
                                break;
                            }
                            continue;
                        }
                        logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " File read error Error: " + std::to_string(errno));
                        success = false;
                        break;
                    }
                    total += static_cast<size_t>(read_bytes);
                }

                if(!success){
                    break;
                }

                rdata[i] = buff.fl;
            }
            tp_end = std::chrono::system_clock::now();
            auto e_time = std::chrono::duration_cast<std::chrono::milliseconds>(tp_end - tp_start).count();

            if(!success){
                break;
            }

            if(p->_recorder)
                p->_recorder->push(rdata.get(), FftProc::chunk_size());

            //hand the chunk over to the send thread
            p->_data->publish();

            logger::log(logger::LLOG::DEBUG, "recv", std::string(__func__) + " Processed (ms): " + std::to_string(e_time));

            /*
                Now let's emulate delay if data loaded from the file
            */
           if(p->if_file() && e_time < FftProc::chunk_interval()){
                logger::log(logger::LLOG::DEBUG, "recv", std::string(__func__) + " Emulated delay for (ms): " + std::to_string(FftProc::chunk_interval()-e_time));
                std::this_thread::sleep_for (std::chrono::milliseconds(FftProc::chunk_interval()-e_time));
           }

        }

        if(p->_recorder)
            p->_recorder->stop(); //flush and close the file

        logger::log(logger::LLOG::INFO, "recv", std::string(__func__) + " Finished");
    }

    /**
     * @brief Check source - STDIN only for now
     *
     * @return true
     * @return false
     */
    const bool check_source() const{
        logger::log(logger::LLOG::INFO, "recv", std::string(__func__));

        if(!if_stdin()) //ALSA device is opened (with retries) by the reader, file is ready
            return true;

        fd_set readfds;
        struct timeval timeout;

        timeout.tv_sec = 4;
        timeout.tv_usec = 0;

        FD_ZERO(&readfds);
        FD_SET(_fd, &readfds);

        int ret = select(_fd+1, &readfds, NULL, NULL, &timeout);
        if(ret<0){
            logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " STDIN Error: " + std::to_string(errno));
            return false;
        }
        if(ret==0){
            logger::log(logger::LLOG::ERROR, "recv", std::string(__func__) + " STDIN not ready. Timeout.");
            return false;
        }

        return true;
    }

    /**
     * @brief
     *
     * @return const int
     */
    const int fd() const{
        return _fd;
    }

    /**
     * @brief
     *
     * @return true
     * @return false
     */
    const bool is_ready() const {
        return (is_alsa() ? static_cast<bool>(_alsa) : _fd>=0);
    }

    /**
     * @brief
     *
     * @return true
     * @return false
     */
    const bool if_stdin() const {
        return _input.source == InputSettings::Source::Stdin;
    }

    const bool if_file() const {
        return _input.source == InputSettings::Source::File;
    }

    const bool is_alsa() const {
        return _input.source == InputSettings::Source::Alsa;
    }

    /**
     * @brief Number of chunks between two heartbeat log records (one minute)
     */
    const uint64_t heartbeat_chunks() const {
        return 60000 / FftProc::chunk_interval();
    }

    CrossDataPtr _data;

private:
    int _fd = -1;
    InputSettings _input;
    std::unique_ptr<AlsaSource> _alsa;
    std::unique_ptr<Recorder> _recorder;
};

}//namespace

#endif
