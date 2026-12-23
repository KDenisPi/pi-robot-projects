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

#include "logger.h"
#include "colormusic.h"
#include "single_instance.h"

void sigHandlerCtrlc(int sign);
int  get_int_value(const char* prm_val, const int val_min, const int val_max, const int val_def);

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

int main (int argc, char* argv[])
{
    bool success = true;

    logger::log_init("/var/log/pi-robot/cmusic_log");
    logger::set_level(logger::LLOG::INFO);
    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " cmusic");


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

        //include HTML output
        if(prm == "--html"){
            dbg_out = true;
        }

        if(prm == "--help" || prm == "-h"){
            std::cout << "cmusicd [--device alsa_device] [--channels 1|2] [--stdin] [--file input_file.raw] [--loop_skip n] [--html] [--data_dir path] [--help] [--palidx n] [--shift n]" << std::endl;
            std::cout << "  Default input: ALSA device " << input.device << ", " << input.channels << " channels" << std::endl;
            exit(EXIT_SUCCESS);
        }
    }

    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " loop skip: " + std::to_string(loop_skip));
    logger::log(logger::LLOG::INFO, "main", std::string(__func__) + " input: " + input.to_string());
    std::clog << "Skip loops for out: " << loop_skip << " Input: " << input.to_string() << " Use HTML (dbg): "
        << dbg_out << " Palette idx: " << palidx << " Shift: " << itms_shift << std::endl;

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

    cmusic::ConsumerSettings cs(loop_skip, palidx, itms_shift);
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
    cmusic::cmusic = std::make_shared<cmusic::ColorMusic>(input, cs, dbg_out);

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
