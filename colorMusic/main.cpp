/**
 * @file main.cpp
 * @author Denis Kudia (dkudja@gmail.com)
 * @brief
 * @version 0.1
 * @date 2022-11-04
 *
 * @copyright Copyright (c) 2022
 *
 */
#include <stdio.h>
#include <stdlib.h>
#include <iostream>
#include <memory>
#include <filesystem>
#include <system_error>
#include <ctime>

#include "logger.h"
#include "colormusic.h"
#include "single_instance.h"
#include "screen_ranges.h"

void sigHandlerCtrlc(int sign);
int  get_int_value(const char* prm_val, const int val_min, const int val_max, const int val_def);
std::string record_path(const std::string& name, const std::string& data_dir);

using namespace std;

/**
 * @brief
 *
 * @param sign
 */
void sigHandlerCtrlc(int sign){

    if(sign == SIGTERM || sign == SIGQUIT || sign == SIGINT){
        std::cout << "Signal detected " << sign << std::endl;

        if(cmusic::cmusic)
            cmusic::cmusic->stop_receiver();
    }
}

int  get_int_value(const char* prm_val, const int val_min, const int val_max, const int val_def){
    try{
        const int val = std::stoi(std::string(prm_val));
        if(val>=val_min && val<=val_max)
            return val;

        return val_def;
    }
    catch(const std::logic_error& ia){ //std::invalid_argument or std::out_of_range
        std::clog << " Invalid value for parameter: " << std::string(prm_val) << std::endl;
        _exit(EXIT_FAILURE);
    }
}

/**
 * @brief Full name of the record file
 *
 * Empty name   - rec_YYYYmmdd_HHMMSS.raw in the data folder
 * Relative     - inside the data folder
 * Absolute     - as is
 */
std::string record_path(const std::string& name, const std::string& data_dir){
    std::string fname = name;
    if(fname.empty()){
        char buff[64];
        const std::time_t now = std::time(nullptr);
        std::strftime(buff, sizeof(buff), "rec_%Y%m%d_%H%M%S.raw", std::localtime(&now));
        fname = buff;
    }

    const std::filesystem::path path(fname);
    if(path.is_absolute())
        return path.string();

    return (std::filesystem::path(data_dir) / path).string();
}

int main (int argc, char* argv[])
{
    bool success = true;

    //before the log: works without the log folder
    for(int i=1; i<argc; i++){
        if(std::string(argv[i]) == "--version"){
            std::cout << "cmusicd " << cmusic::version_string() << std::endl;
            exit(EXIT_SUCCESS);
        }
    }

    logger::log_init("/var/log/pi-robot/cmusic_log");
    logger::set_level(logger::LLOG::INFO);
    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " cmusic " + cmusic::version_string());


    if(signal(SIGTERM, sigHandlerCtrlc) == SIG_ERR){
        _exit(EXIT_FAILURE);
    }

    if(signal(SIGQUIT, sigHandlerCtrlc) == SIG_ERR){
        _exit(EXIT_FAILURE);
    }

    if(signal(SIGINT, sigHandlerCtrlc) == SIG_ERR){
        _exit(EXIT_FAILURE);
    }


    //
    //Command line parameters
    //
    int loop_skip = 3, palidx = 0, itms_shift = 0;
    cmusic::InputSettings input;
    std::string data_dir = "./data/";
    bool dbg_out = false;
    bool record = false;
    bool screen = false;
    int screen_skip = 0;
    int32_t screen_color = cmusic::ConsumerSettings::screen_default_color;
    int screen_range = 0;
    std::string record_name;
    for(int i=1; i<argc; i++){
        const std::string prm = std::string(argv[i]);

        //define how many measurements shoud be ignored for ooutput
        if( prm == "--loop_skip"){
            if(i+1 < argc){
                loop_skip = get_int_value(argv[i+1], 0, 6, 3);
            }
        }

        //select another palette for output
        if( prm == "--palidx"){
            if(i+1 < argc){
                palidx = get_int_value(argv[i+1], 0, 1, 0);
            }
        }

        //shift items before output
        if( prm == "--shift"){
            if(i+1 < argc){
                itms_shift = get_int_value(argv[i+1], 1, 6, 0);
            }
        }

        //input filename (raw FLOAT_LE mono)
        if(prm == "--file"){
            if(i+1 < argc){
              input.source = cmusic::InputSettings::Source::File;
              input.filename  = std::string(argv[i+1]);
            }
        }

        //raw FLOAT_LE mono on stdin (arecord pipeline)
        if(prm == "--stdin"){
            input.source = cmusic::InputSettings::Source::Stdin;
        }

        //ALSA capture device
        if(prm == "--device"){
            if(i+1 < argc){
              input.device  = std::string(argv[i+1]);
            }
        }

        //ALSA capture channels: 1 - mono, 2 - stereo averaged to mono
        if(prm == "--channels"){
            if(i+1 < argc){
              input.channels  = static_cast<unsigned int>(get_int_value(argv[i+1], 1, 2, 2));
            }
        }

        //folder for output files (HTML)
        if(prm == "--data_dir"){
            if(i+1 < argc){
              data_dir  = std::string(argv[i+1]);
            }
        }

        //record received samples (raw FLOAT_LE mono), the file name is optional
        if(prm == "--record"){
            record = true;
            if(i+1 < argc && std::string(argv[i+1]).rfind("--", 0) != 0){
                record_name = std::string(argv[i+1]);
            }
        }

        //spectrum bars on the screen (SDL2)
        if(prm == "--screen"){
            screen = true;
        }

        //define how many measurements shoud be ignored for the screen output
        if(prm == "--screen_skip"){
            if(i+1 < argc){
                screen_skip = get_int_value(argv[i+1], 0, 6, 0);
            }
        }

        //screen bar color: RRGGBB (hex, '#' or 0x allowed) or "palette" - color by frequency
        if(prm == "--screen_color"){
            if(i+1 < argc){
                std::string val = std::string(argv[i+1]);
                if(val == "palette"){
                    screen_color = cmusic::ConsumerSettings::screen_palette;
                }
                else{
                    if(!val.empty() && val[0] == '#') val = val.substr(1);
                    else if(val.rfind("0x", 0) == 0 || val.rfind("0X", 0) == 0) val = val.substr(2);

                    size_t pos = 0;
                    long color = -1;
                    try{ color = std::stol(val, &pos, 16); } catch(const std::logic_error&){}
                    if(val.size() != 6 || pos != val.size() || color < 0){
                        std::cerr << "Invalid --screen_color: " << argv[i+1] << " (expected RRGGBB or palette)" << std::endl;
                        exit(EXIT_FAILURE);
                    }
                    screen_color = static_cast<int32_t>(color);
                }
            }
        }

        //screen interval shown at start: name or number (screen_ranges.h); keys switch it on the fly
        if(prm == "--screen_range"){
            if(i+1 < argc){
                screen_range = cmusic::screen_range_index(argv[i+1]);
                if(screen_range < 0){
                    std::cerr << "Invalid --screen_range: " << argv[i+1] << " (expected " << cmusic::screen_range_names() << " or 1-" << cmusic::screen_ranges_count << ")" << std::endl;
                    exit(EXIT_FAILURE);
                }
            }
        }

        //include HTML output
        if(prm == "--html"){
            dbg_out = true;
        }

        if(prm == "--help" || prm == "-h"){
            std::cout << "cmusicd " << cmusic::version_string() << std::endl;
            std::cout << "cmusicd [--device alsa_device] [--channels 1|2] [--stdin] [--file input_file.raw] [--loop_skip n] [--html] [--data_dir path] [--record [file.raw]] [--screen] [--screen_skip n] [--screen_color RRGGBB|palette] [--screen_range " << cmusic::screen_range_names() << "] [--version] [--help] [--palidx n] [--shift n]" << std::endl;
            std::cout << "  Default input: ALSA device " << input.device << ", " << input.channels << " channels" << std::endl;
            exit(EXIT_SUCCESS);
        }
    }

    if(record){
        input.record = record_path(record_name, data_dir);
    }

    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " loop skip: " + std::to_string(loop_skip));
    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " input: " + input.to_string());
    std::clog << "Skip loops for out: " << loop_skip << " Input: " << input.to_string() << " Use HTML (dbg): "
        << dbg_out << " Screen: " << screen << " skip: " << screen_skip << " Palette idx: " << palidx << " Shift: " << itms_shift << std::endl;

    //ALSA hw devices are exclusive: allow only one capturing instance
    cmusic::SingleInstance instance_lock;
    if(input.source == cmusic::InputSettings::Source::Alsa){
        std::string lock_error;
        if(!instance_lock.acquire(lock_error)){
            logger::log(logger::LLOG::ERROR, "main", std::string(__func__) + " " + lock_error);
            std::cerr << lock_error << std::endl;

            logger::finish();
            logger::release();
            exit(EXIT_FAILURE);
        }
        logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " Lock: " + instance_lock.path());
    }

    if(screen && !cmusic::ColorMusic::screen_supported()){
        const std::string msg = "Built without screen support: install libsdl2-dev and run cmake again";
        logger::log(logger::LLOG::ERROR, "main", std::string(__func__) + " " + msg);
        std::cerr << msg << std::endl;

        logger::finish();
        logger::release();
        exit(EXIT_FAILURE);
    }

    cmusic::ConsumerSettings cs(loop_skip, palidx, itms_shift);
    cs.set_screen_skip(screen_skip);
    cs.set_screen_color(screen_color);
    cs.set_screen_range(screen_range);
    cs.set_rdirect(data_dir);

    //create the output folder if needed
    {
        std::error_code ec;
        std::filesystem::create_directories(cs.rdirect(), ec);
        if(ec){
            const std::string msg = "Cannot create data folder " + cs.rdirect() + ": " + ec.message();
            logger::log(logger::LLOG::ERROR, "main", std::string(__func__) + " " + msg);
            std::cerr << msg << std::endl;

            logger::finish();
            logger::release();
            exit(EXIT_FAILURE);
        }
    }
    //record file folder (it may differ from the data folder) and protection of the input file
    if(record){
        std::error_code ec;
        const std::filesystem::path rpath(input.record);
        std::string msg;

        if(rpath.has_parent_path())
            std::filesystem::create_directories(rpath.parent_path(), ec);
        if(ec)
            msg = "Cannot create record folder " + rpath.parent_path().string() + ": " + ec.message();
        else if(input.source == cmusic::InputSettings::Source::File && std::filesystem::equivalent(rpath, input.filename, ec))
            msg = "Record file is the input file: " + input.record;

        if(!msg.empty()){
            logger::log(logger::LLOG::ERROR, "main", std::string(__func__) + " " + msg);
            std::cerr << msg << std::endl;

            logger::finish();
            logger::release();
            exit(EXIT_FAILURE);
        }
    }

    cmusic::cmusic = std::make_shared<cmusic::ColorMusic>(input, cs, dbg_out, screen);

    if(cmusic::cmusic->start()){
        cmusic::cmusic->wait();
    }

    cmusic::cmusic->stop();

    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " finished");

    logger::finish();
    logger::release();

    std::clog << "Finished " << success << std::endl;
    exit( (success ? EXIT_SUCCESS : EXIT_FAILURE));
}
