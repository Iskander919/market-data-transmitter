#include "md_publisher.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <rte_ether.h>
#include <rte_launch.h>

namespace exchange_dpdk {

    MDPublisher::MDPublisher(int argc, char **argv, Logger *logger,  exchange::MarketUpdateLFQueue *marketUpdateQueue) 
        : _argc(argc), _argv(argv), _logger(logger), _marketUpdateQueue(marketUpdateQueue) { 

        if(_argc == 0 || _argc < 0) {

            std::cerr << "MDPublisher(DPDK):MDPublisher(): argc = 0 or argc < 0\n";
            std::abort();

        }

        if(_argv == nullptr) {

            std::cerr << "MDPublisher(DPDK):MDPublisher(): argv = nullptr\n";
            std::abort();

        }

        if(_logger == nullptr) {

            std::cerr << "MDPublisher(DPDK):MDPublisher(): logger = nullptr\n";
            std::abort();

        }

        if(_marketUpdateQueue == nullptr) {

            std::cerr << "MDPublisher(DPDK):MDPublisher(): marketUpdateQueue = nullptr\n";
            std::abort();

        }

    }

    MDPublisher::~MDPublisher() { 

        int returnVal = publisherShutdown();

        if(returnVal < 0) {

            std::cerr << "MDPublisher(DPDK)::~MDPublisher: failed to shut down DPDK publisher\n";

        }

    }

    int MDPublisher::setMacAddresses(const std::string &dstMac, const std::string &srcMac) {

        if (_run.load(std::memory_order_relaxed))
            return -EBUSY;

        if (dstMac.find('\0') != std::string::npos || srcMac.find('\0') != std::string::npos)
            return -EINVAL;

        rte_ether_addr dst{};
        rte_ether_addr src{};

        if (rte_ether_unformat_addr(dstMac.c_str(), &dst) != 0 ||
            rte_ether_unformat_addr(srcMac.c_str(), &src) != 0)
            return -EINVAL;

        // source must be nonzero unicast. destination may also be multicast.
        if (!rte_is_valid_assigned_ether_addr(&src) ||
            rte_is_zero_ether_addr(&dst) || rte_is_broadcast_ether_addr(&dst))
            return -EINVAL;

        std::memcpy(_dstMac, dst.addr_bytes, sizeof(_dstMac));
        std::memcpy(_srcMac, src.addr_bytes, sizeof(_srcMac));

        return 0;

    }

    int MDPublisher::setIPv4Addresses(const std::string &dstIp, const std::string &srcIp) {

        if (_run.load(std::memory_order_relaxed))
            return -EBUSY;

        if (dstIp.find('\0') != std::string::npos || srcIp.find('\0') != std::string::npos)
            return -EINVAL;

        in_addr dst{};
        in_addr src{};

        if (inet_pton(AF_INET, dstIp.c_str(), &dst) != 1 ||
            inet_pton(AF_INET, srcIp.c_str(), &src) != 1)
            return -EINVAL;

        const uint32_t srcHost = ntohl(src.s_addr);
        const uint32_t dstHost = ntohl(dst.s_addr);

        if (srcHost == INADDR_ANY || srcHost == INADDR_BROADCAST || IN_MULTICAST(srcHost) ||
            dstHost == INADDR_ANY || dstHost == INADDR_BROADCAST)
            return -EINVAL;

        // inet_pton already produces network byte order.
        std::memcpy(_dstIp, &dst.s_addr, sizeof(_dstIp));
        std::memcpy(_srcIp, &src.s_addr, sizeof(_srcIp));

        return 0;
    }

    int MDPublisher::setUDPPorts(int srcPort, int dstPort) {

        if (_run.load(std::memory_order_relaxed))
            return -EBUSY;

        if (srcPort < 1 || srcPort > 65535 || dstPort < 1 || dstPort > 65535)
            return -EINVAL;

        _srcPort = srcPort;
        _dstPort = dstPort;

        return 0;
    }

    /**
     * @brief configures EAL, ports, queues and mempool
     * */ 
    int MDPublisher::initTransmitter() {

        int returnVal = -1;

        returnVal = rte_eal_init(_argc, _argv);

        if(returnVal < 0) {

            std::cerr << "MDPublisher(DPDK):initTransmitter: rte_eal_init() returned error:" << rte_errno << "\n";

            return returnVal;

        }

        _ealOwned = true;

        int16_t id = 0;
        int16_t totalPortCount = 0;

        // detecting available ports and adding them to the array
        // of available ports
        RTE_ETH_FOREACH_DEV(id) {

            port_ids[totalPortCount] = id; 

            totalPortCount++;

            if(totalPortCount > RTE_MAX_ETHPORTS) {

                std::cerr << "MDPublisher(DPDK):initTransmitter: totalPortCount exceeded RTE_MAX_ETHPORTS\n";
                publisherShutdown();
                
                return -1;
            }

        }

        if(totalPortCount == 0) {

            std::cerr << "MDPublisher(DPDK): initTransmitter: totalPortCount = 0, no available ports found\n";
            publisherShutdown();

            return -1;
        }

        std::cout << "MDPublisher(DPDK):initTransmitter(): total ports detected: " << totalPortCount << std::endl; 

        // creating memory pool:
        _mempool = rte_pktmbuf_pool_create("mempool1", MPOOL_CAPACITY, 
            MPOOL_CACHE_CAPACITY, MPOOL_PRIVATE_CAPACITY, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());

        if(_mempool == nullptr) {

            std::cerr << "MDPublisher(DPDK):initTransmitter(): mempool creation failed\n";
            publisherShutdown();
            return -1; 
        }

        // configuring port 
        _portConf = {
            .rxmode = {

                .mq_mode = RTE_ETH_MQ_RX_NONE

            },

            .txmode = {

                .mq_mode = RTE_ETH_MQ_TX_NONE

            }
        };

        returnVal = rte_eth_dev_configure(port_ids[0], RX_QUEUES, TX_QUEUES, &_portConf);

        if(returnVal < 0) {

            std::cerr << "MDPublisher(DPDK):initTransmitter failed to configure port\n";

            publisherShutdown();

            return returnVal;
        }

        _portId = port_ids[0];
        _portOwned = true;

        // configuring queues
        // getting the id of the socket on which a current thread running on
        coreSocketId = rte_socket_id(); 
        // getting the id of the socket to which an Ethernet device is connected
        portSocketId = rte_eth_dev_socket_id(port_ids[0]);

        for(uint16_t i = 0; i < TX_QUEUES; ++i) {

            returnVal = rte_eth_tx_queue_setup(port_ids[0], i, NB_TX_DESC, portSocketId >= 0 ? portSocketId : coreSocketId, 
                nullptr);

            if(returnVal < 0) {

                std::cerr << "MDPublisher(DPDK):initTransmitter(): rte_eth_tx_queue_setup failed. Returned " 
                    << returnVal << "\n";

                publisherShutdown();    

                return returnVal;

            }

            std::cout << "MDPublisher(DPDK):initTransmitter(): port setup successful. Port id: " << 
                (portSocketId >= 0 ? portSocketId : coreSocketId) << std::endl;

        }

        // enabling promiscuous mode (maybe)

        // startting the ethernet interface;
        returnVal = rte_eth_dev_start(port_ids[0]);

        if(returnVal < 0) {

            std::cerr << "MDPublisher(DPDK):initTransmitter(): rte_eth_dev_start() failed. Returned " << returnVal << "\n";

            publisherShutdown();

            return returnVal;

        }

        _portStarted = true;

        return 0;

    }

    int MDPublisher::runPublisher_DPDK() {

        int returnVal = -1;

        while(_run) {

            // getting a market struct from the queue and converting it into bytes
            exchange::marketDataTypeDef *updateToSend = _marketUpdateQueue -> getNextSlotToRead();
            
            if(updateToSend == nullptr) {

                rte_pause();

                continue;

            }

            // getting a pointer to the memory buffer in the memory pool
            rte_mbuf *packet = nullptr;

            // returnVal = rte_mempool_get(_mempool, reinterpret_cast<void**>(&packet));
            packet = rte_pktmbuf_alloc(_mempool);

            if (packet == nullptr) {

                _logger -> log("MDPublisher(DPDK):runPublisher_DPDK: rte_mempool_get failed\n");
                return -1;

            }

            // we are getting pointer to the main memory area of the packet
            uint8_t *pData = rte_pktmbuf_mtod(packet, uint8_t *);

            // setting headers of the packet we are preparing to send 
            // setting Ethernet headers (we put it at the very start of the buffer that pData points to)
            rte_ether_hdr *const etherHeader = reinterpret_cast<rte_ether_hdr*>(pData);

            // rte_cpu_to_be_16 guarantees big endianness
            etherHeader -> ether_type = rte_cpu_to_be_16(RTE_ETHER_TYPE_IPV4);

            // setting source and destination MACs
            std::copy_n(_dstMac, MAC_SIZE, etherHeader -> dst_addr.addr_bytes);
            std::copy_n(_srcMac, MAC_SIZE, etherHeader -> src_addr.addr_bytes);

            // setting IPv4 headers 
            rte_ipv4_hdr *const ipv4Header = reinterpret_cast<rte_ipv4_hdr*>(pData + sizeof(*etherHeader));
            
            ipv4Header -> version         = 4;                     // setting version as 4
            ipv4Header -> ihl             = 5;                     // setting ip header length (5 * 4 = 20 bytes) why?
            ipv4Header -> type_of_service = 0;                     // DSCP = 0, ECN = 0 (packets priority);

            constexpr uint16_t ipLength = sizeof(rte_ipv4_hdr) + sizeof(rte_udp_hdr) + exchange::marketDataStructSize;
            ipv4Header -> total_length    = rte_cpu_to_be_16(ipLength); // size of the IPv4 packet
            ipv4Header -> packet_id       = 0;                     // we do not fragmentate the packet
            ipv4Header -> fragment_offset 
                = rte_cpu_to_be_16(RTE_IPV4_HDR_DF_FLAG);          // setting the packet as non-fragmented and fragment offset = 0
            ipv4Header -> time_to_live    = 64;
            ipv4Header -> next_proto_id   = 17;                    // setting the protocol as UDP

            std::memcpy(&ipv4Header -> dst_addr, _dstIp, sizeof(ipv4Header -> dst_addr));
            std::memcpy(&ipv4Header -> src_addr, _srcIp, sizeof(ipv4Header -> src_addr));

            ipv4Header -> hdr_checksum = 0;
            ipv4Header -> hdr_checksum = rte_ipv4_cksum(ipv4Header);

            // setting UDP headers
            rte_udp_hdr *const udpHdr = reinterpret_cast<rte_udp_hdr*>(pData + sizeof(*etherHeader) + sizeof(*ipv4Header));

            udpHdr -> src_port  = rte_cpu_to_be_16(_srcPort);
            udpHdr -> dst_port  = rte_cpu_to_be_16(_dstPort);
            udpHdr -> dgram_len = rte_cpu_to_be_16(sizeof(rte_udp_hdr) + exchange::marketDataStructSize);
            udpHdr -> dgram_cksum = rte_cpu_to_be_16(0);

            // getting the pointer on the payload 
            uint8_t *payloadPtr = pData + sizeof(*etherHeader) + sizeof(*ipv4Header) + sizeof(*udpHdr);

            std::array<uint8_t, exchange::marketDataStructSize> bytesToSend = 
                MarketDataProtocolUtils::combineByteSequence(*updateToSend);

            std::memcpy(payloadPtr, bytesToSend.data(), exchange::marketDataStructSize);

            // setting total length of the packet
            packet -> data_len = packet -> pkt_len = sizeof(rte_ether_hdr) + sizeof(rte_ipv4_hdr) + sizeof(rte_udp_hdr) +
                exchange::marketDataStructSize; // ?

            // sending the preapred pack - we push it to the tx queue
            const uint16_t txPackets = rte_eth_tx_burst(port_ids[0], 0, &packet, 1);

            // in case we failed to send a packet
            if(txPackets == 0) {

                _logger -> log("MDPublisher::runPublisher_DPDK: txPackets = 0\n");
                rte_pktmbuf_free(packet);

            }

            _marketUpdateQueue -> updateReadIndex();

        }

        return 0;

    }

    /**
     * @brief 
     */
    int MDPublisher::publisherShutdown() {

        // Wait for the publisher to finish before releasing DPDK resources.
        const int runResult = stopPublisher();
        if (runResult < 0)
            std::cerr << "MDPublisher(DPDK): publisher stopped with error " << runResult << '\n';

        if(_portStarted) {

            const int returnVal = rte_eth_dev_stop(_portId);
            if(returnVal < 0) 
                return returnVal;

            _portStarted = false;

        }

        if(_portOwned) {

            const int returnVal = rte_eth_dev_close(_portId);
            if(returnVal < 0)
                return returnVal;

            _portOwned = false;
            _portId = RTE_MAX_ETHPORTS;

        }

        if(_mempool != nullptr) {

            rte_mempool_free(_mempool);
            _mempool = nullptr;

        }

        if(_ealOwned) {

            _ealOwned = false;
            const int returnVal = rte_eal_cleanup();
            if(returnVal < 0) {

                return returnVal;

            }

        }

        return 0;

    }

    int MDPublisher::startPublisher(unsigned int lcoreId) {

        if (!_ealOwned || !_portStarted || _mempool == nullptr)
            return -EINVAL;

        if (rte_lcore_id() != rte_get_main_lcore())
            return -EPERM;

        if (_publisherLcore != LCORE_ID_ANY)
            return -EBUSY;

        if (lcoreId >= RTE_MAX_LCORE || lcoreId == rte_get_main_lcore() || !rte_lcore_is_enabled(lcoreId))
            return -EINVAL;

        _run.store(true, std::memory_order_relaxed);

        const int rc = rte_eal_remote_launch(
            [](void *arg) -> int {
                auto *publisher = static_cast<MDPublisher*>(arg);
                const int result = publisher->runPublisher_DPDK();
                publisher->_run.store(false, std::memory_order_relaxed);
                return result;
            },
            this,
            lcoreId
        );

        if (rc < 0) {
            _run.store(false, std::memory_order_relaxed);
            return rc;
        }

        _publisherLcore = lcoreId;
        return 0;

    }

    int MDPublisher::stopPublisher() {

        if (_publisherLcore == LCORE_ID_ANY)
            return 0;

        _run.store(false, std::memory_order_relaxed);

        const int rc = rte_eal_wait_lcore(_publisherLcore);
        _publisherLcore = LCORE_ID_ANY;
        return rc;

    }

}
