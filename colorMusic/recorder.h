/**
 * @file recorder.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief Records received chunks to a raw FLOAT_LE mono file (replay with --file)
 * @version 0.1
 * @date 2026-12-23
 *
 * @copyright Copyright (c) 2026
 *
 */

#ifndef CMUSIC_RECORDER
#define CMUSIC_RECORDER

#include <cstdio>
#include <cstring>
#include <cerrno>
#include <string>
#include <vector>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>

#include "logger.h"

namespace cmusic {

/**
 * @brief Raw recorder
 *
 * The receiver thread only copies a chunk into a queue (push), a separate thread writes
 * the queue to disk. A slow disk (SD card) never blocks the capture: if the queue is full
 * the chunk is dropped and counted.
 */
class Recorder {
public:
    /**
     * @param filename   output file, created or truncated
     * @param max_queue  chunks kept in memory before dropping (250 chunks = 10 s)
     */
    Recorder(const std::string& filename, const size_t max_queue = 250) : _filename(filename), _max_queue(max_queue) {
    }

    virtual ~Recorder(){
        stop();
    }

    /**
     * @brief Open the file and start the writer thread
     */
    bool start(){
        _file = std::fopen(_filename.c_str(), "wb");
        if(!_file){
            logger::log(logger::LLOG::ERROR, "rec", std::string(__func__) + " Cannot create " + _filename + ": " + std::strerror(errno));
            return false;
        }

        logger::log(logger::LLOG::INFO, "rec", std::string(__func__) + " Recording to " + _filename);
        _writer = std::thread(&Recorder::writer, this);
        return true;
    }

    /**
     * @brief Write the rest of the queue, close the file
     */
    void stop(){
        {
            std::lock_guard<std::mutex> lk(_mutex);
            _stop = true;
        }
        _cv.notify_one();

        if(_writer.joinable())
            _writer.join();

        if(_file){
            std::fclose(_file);
            _file = nullptr;
            logger::log(logger::LLOG::INFO, "rec", std::string(__func__) + " Closed " + _filename + " Chunks: " + std::to_string(_written.load()) +
                " Dropped: " + std::to_string(_dropped.load()) + (_failed ? " Write error" : ""));
        }
    }

    /**
     * @brief Receiver side: queue one chunk (never blocks on disk)
     */
    template<typename T>
    void push(const T* data, const int n){
        std::vector<float> chunk(data, data + n);
        {
            std::lock_guard<std::mutex> lk(_mutex);
            if(_failed)
                return;

            if(_queue.size() >= _max_queue){
                if(_dropped++ == 0)
                    logger::log(logger::LLOG::ERROR, "rec", std::string(__func__) + " Disk is too slow, dropping chunks");
                return;
            }
            _queue.push_back(std::move(chunk));
        }
        _cv.notify_one();
    }

    const uint64_t dropped() const { return _dropped; }
    const uint64_t written() const { return _written; }
    const std::string& filename() const { return _filename; }

private:
    void writer(){
        std::unique_lock<std::mutex> lk(_mutex);
        for(;;){
            _cv.wait(lk, [this]{ return _stop || !_queue.empty(); });
            if(_queue.empty()) //stop requested and everything is written
                break;

            std::vector<float> chunk = std::move(_queue.front());
            _queue.pop_front();

            lk.unlock();
            const size_t res = std::fwrite(chunk.data(), sizeof(float), chunk.size(), _file);
            lk.lock();

            if(res != chunk.size()){
                logger::log(logger::LLOG::ERROR, "rec", std::string(__func__) + " Write error " + _filename + ": " + std::strerror(errno) + ". Recording stopped");
                _failed = true;
                _queue.clear();
                break;
            }
            _written++;
        }
    }

    std::string _filename;
    size_t _max_queue;
    FILE* _file = nullptr;

    std::thread _writer;
    std::mutex _mutex;
    std::condition_variable _cv;
    std::deque<std::vector<float>> _queue;
    bool _stop = false;
    bool _failed = false;

    std::atomic<uint64_t> _written{0};  //read by the receiver heartbeat
    std::atomic<uint64_t> _dropped{0};
};

}//namespace

#endif
