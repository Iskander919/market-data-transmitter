#pragma once

#include <atomic>
#include <string>
#include <iostream>

#include "lock_free_queue.h"
#include "matching_engine.h"
#include "md_protocol.h"

// dpdk headers
#include <rte_eal.h>
#include <rte_errno.h>
#include <rte_ethdev.h>
#include <rte_lcore.h>
#include <rte_mbuf.h>

namespace exchange_dpdk {

    class MDPublisher {
    public:

        MDPublisher(int argc, char **argv, Logger *logger, exchange::MarketUpdateLFQueue *marketUpdateQueue);
        ~MDPublisher();

        int initTransmitter();
        int runPublisher_DPDK();

        // Configure before starting the publisher; serialize setters with start/stop.
        // Return 0 on success, -EINVAL for invalid input, or -EBUSY while running.
        // Invalid input leaves the previous configuration unchanged.
        int setMacAddresses(const std::string &dstMacStr, const std::string &srcMacStr);

        int setIPv4Addresses(const std::string &dstIp, const std::string &srcIp);

        int setUDPPorts(int srcPort, int dstPort);

        // Call after successful initTransmitter() and address/port configuration.
        // Start, stop and destroy the publisher from the main EAL lcore.
        int startPublisher(unsigned int lcoreId);
        int stopPublisher();

    private:
        exchange::MarketUpdateLFQueue *_marketUpdateQueue = nullptr;

        rte_mempool *_mempool = nullptr;

        Logger *_logger = nullptr;

        int _argc = 0;
        char **_argv = nullptr;

        // array for storing port ids
        uint16_t port_ids[RTE_MAX_ETHPORTS] = {0};

        const unsigned int MPOOL_CAPACITY       = 1023;
        const unsigned int MPOOL_CACHE_CAPACITY = 512;
        const uint16_t MPOOL_PRIVATE_CAPACITY = 0;

        const uint16_t RX_QUEUES = 0;
        const uint16_t TX_QUEUES = 1;

        int16_t coreSocketId = -1;
        int16_t portSocketId = -1;

        const uint16_t NB_TX_DESC = 256;

        rte_eth_conf _portConf;

        std::atomic<bool> _run = false;

        // mac address for ethernet 
        const size_t MAC_SIZE = 6;
        uint8_t _dstMac[6] = {};
        uint8_t _srcMac[6] = {};

        // ip adresses
        const size_t IP_SIZE = 4;
        uint8_t _dstIp[4] = {};
        uint8_t _srcIp[4] = {};

        // ports 
        int _dstPort = -1;
        int _srcPort = -1; 

        // defining bool variables that store the status of core components of DPDK
        // publisher (eal, port, port operations)
        bool _ealOwned    = false;
        bool _portOwned   = false;
        bool _portStarted = false;

        uint16_t _portId = RTE_MAX_ETHPORTS;

        // implements clenaup of the resources 
        int publisherShutdown();

        unsigned int _publisherLcore = LCORE_ID_ANY;

    };

}
