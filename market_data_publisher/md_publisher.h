#pragma once

#include <atomic>
#include <string>
#include <thread>
#include <iostream>

#include "sockets.h"

// implements multicast UDP publisher
class MDPublisher {
public:

    MDPublisher(std::string ip, int port, std::string interface, int ttl, Logger *logger);
    ~MDPublisher();

    int initUdpSocket();

private:

    std::thread _publisherThread;
    std::atomic<bool> _run;

    std::string _ip = "";
    std::string _interface = "";
    int _port = -1;
    int _ttl  = -1;
    Logger _logger;


    void _runPublisherThread();

};