#pragma once

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <iostream>

#include "sockets.h"
#include "lock_free_queue.h"
#include "matching_engine.h"
#include "md_protocol.h"

// dpdk headers
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>

namespace exchange_dpdk {

    class MDPublisher {
    public:

        MDPublisher(int argc, char **argv);
        ~MDPublisher();

        int initTransmitter();

    private:
        exchange::MarketUpdateLFQueue *_marketUpdateQueue = nullptr;

        rte_mempool *_mempool = nullptr;

        int _argc = 0;
        char **_argv = nullptr;

        // array for storing port ids
        uint16_t port_ids[RTE_MAX_ETHPORTS] = {0};

    };

}

namespace exchange {
    // implements multicast UDP publisher
    class MDPublisher {
    public:

        MDPublisher(std::string ip, int port, std::string interface, int ttl, Logger *logger, 
            MarketUpdateLFQueue *marketUpdateQueue);
        ~MDPublisher();

        int initUdpSocket();

        bool startPublisherThread();
        
        bool stopPublisherThread();

    private:

        std::thread _publisherThread;
        std::atomic<bool> _run;

        std::string _ip = "";
        std::string _interface = "";
        int _port = -1;
        int _ttl  = -1;
        Logger *_logger = nullptr;

        Sockets socket;
        int _fd = -1;

        MarketUpdateLFQueue *_marketUpdateQueue = nullptr;


        void runPublisherThread();

    };

}