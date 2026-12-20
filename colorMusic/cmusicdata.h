/**
 * @file cmusicdata.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief
 * @version 0.1
 * @date 2023-11-27
 *
 * @copyright Copyright (c) 2023
 *
 */

#ifndef CMUSIC_CMUSICDATA
#define CMUSIC_CMUSICDATA

#include <unistd.h>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <utility>

namespace cmusic {

/**
 * @brief Triple buffer used to pass chunks from Receiver (producer) to Sender (consumer)
 *
 * Receiver always owns the write buffer, Sender always owns the read buffer,
 * the third one holds the latest published chunk. Buffers are only exchanged
 * under the mutex, so a buffer is never written while Sender processes it.
 * If Sender is slower than Receiver the oldest unprocessed chunk is dropped.
 */
template<class T>
class CMusicData {
public:
    using RawData = std::shared_ptr<T[]>;

    CMusicData(const int bsize) : _bsize(bsize) {
        logger::log(logger::LLOG::INFO, "cmdata", std::string(__func__));
        for(auto& b : buff)
            b = RawData(new T[_bsize]());
    }

    virtual ~CMusicData(){
        logger::log(logger::LLOG::INFO, "cmdata", std::string(__func__));
    }

    const int get_size() const {
        return _bsize;
    }

    /**
     * @brief Receiver side: buffer to fill (owned by Receiver until publish())
     */
    const RawData write_buffer() const {
        return buff[_write];
    }

    /**
     * @brief Receiver side: zero the write buffer
     */
    void clear_write_buffer() {
        for(int i=0; i<get_size(); i++)
            buff[_write][i] = 0;
    }

    /**
     * @brief Receiver side: publish the filled write buffer and take a free one
     */
    void publish() {
        {
            std::lock_guard<std::mutex> lk(_mtx);
            std::swap(_write, _ready);
            _new_data = true;
        }
        _cv.notify_one();
    }

    /**
     * @brief Sender side: wait for a new chunk and take ownership of it
     *
     * @param timeout
     * @return true - read_buffer() contains a new chunk
     * @return false - timeout, nothing new
     */
    bool acquire(const std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lk(_mtx);
        if(!_cv.wait_for(lk, timeout, [this]{ return _new_data; }))
            return false;

        std::swap(_read, _ready);
        _new_data = false;
        return true;
    }

    /**
     * @brief Sender side: buffer taken by the last successful acquire()
     */
    const RawData read_buffer() const {
        return buff[_read];
    }

private:
    RawData buff[3];
    int _bsize;

    int _write = 0;         //owned by Receiver
    int _ready = 1;         //latest published chunk (guarded by _mtx)
    int _read  = 2;         //owned by Sender
    bool _new_data = false; //guarded by _mtx

    std::mutex _mtx;
    std::condition_variable _cv;
};

using CrossData = CMusicData<double>;
using CrossDataPtr = std::shared_ptr<CrossData>;

}

#endif
