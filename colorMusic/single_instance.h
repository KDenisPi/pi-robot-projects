/**
 * @file single_instance.h
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief Single-instance lock: only one cmusicd may capture from ALSA at a time
 * @version 0.1
 * @date 2026-12-22
 *
 * @copyright Copyright (c) 2026
 *
 */

#ifndef CMUSIC_SINGLE_INSTANCE
#define CMUSIC_SINGLE_INSTANCE

#include <string>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>

namespace cmusic {

/**
 * @brief Exclusive flock() on a lock file, held until the process exits.
 *
 * The kernel releases the lock when the process ends, also after a crash or kill -9,
 * so a stale lock file never blocks a new start. The file is not deleted on exit:
 * deleting it would let two processes lock two different files.
 *
 * The file contains the PID of the owner, for the error message of a second instance.
 * If the file was created by another user (e.g. root via systemd), it is opened read-only:
 * flock() works on it, only the PID is not updated.
 */
class SingleInstance {
public:
    static const char* default_path() {
        return "/run/lock/cmusicd.lock";
    }

    explicit SingleInstance(const std::string& path = default_path()) : _path(path) {}

    ~SingleInstance(){
        if(_fd >= 0){
            close(_fd);  //releases the lock
        }
    }

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    /**
     * @brief Try to take the lock
     *
     * @param error  reason on failure, including the PID of the running instance if known
     * @return true  this is the only instance
     */
    bool acquire(std::string& error){
        bool writable = true;
        _fd = open(_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if(_fd < 0 && errno == EACCES){
            writable = false;
            _fd = open(_path.c_str(), O_RDONLY | O_CLOEXEC);
        }
        if(_fd < 0){
            error = "Cannot open lock file " + _path + ": " + std::strerror(errno);
            return false;
        }

        if(flock(_fd, LOCK_EX | LOCK_NB) < 0){
            const int err = errno;
            if(err == EWOULDBLOCK){
                const std::string owner = read_pid();
                error = "Another cmusicd is already running" + (owner.empty() ? std::string() : " (PID " + owner + ")") +
                    ", lock file " + _path;
            }
            else{
                error = "Cannot lock " + _path + ": " + std::strerror(err);
            }
            close(_fd);
            _fd = -1;
            return false;
        }

        if(writable){
            const std::string pid = std::to_string(getpid()) + "\n";
            if(ftruncate(_fd, 0) == 0){
                const ssize_t res = pwrite(_fd, pid.c_str(), pid.size(), 0);
                (void)res; //PID in the file is informational only
            }
        }
        return true;
    }

    const std::string& path() const {
        return _path;
    }

private:
    const std::string read_pid() const {
        char buff[32] = {0};
        const ssize_t len = pread(_fd, buff, sizeof(buff) - 1, 0);
        if(len <= 0){
            return std::string();
        }
        std::string pid(buff, static_cast<size_t>(len));
        while(!pid.empty() && (pid.back() == '\n' || pid.back() == '\r' || pid.back() == ' ')){
            pid.pop_back();
        }
        return pid;
    }

    std::string _path;
    int _fd = -1;
};

}//namespace

#endif
