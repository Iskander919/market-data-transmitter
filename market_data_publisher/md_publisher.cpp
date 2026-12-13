#include "md_publisher.h"

namespace exchange_dpdk {

    MDPublisher::MDPublisher(int argc, char **argv) : _argc(argc), _argv(argv) { 

        if(_argc == 0 || _argc < 0) {

            std::cerr << "MDPublisher (DPDK):MDPublisher: argc = 0 or argc < 0\n";
            std::abort();

        }

        if(_argv == nullptr) {

            std::cerr << "MDPublisher (DPDK):MDPublisher argv = nullptr\n";
            std::abort();

        }

    }
    MDPublisher::~MDPublisher() { }

    // configures EAL, ports, queues and mempool
    int MDPublisher::initTransmitter() {

        int returnVal = -1;

        returnVal = rte_eal_init(_argc, _argv);

        if(returnVal < 0) {

            std::cerr << "MDPublisher (DPDK):initTransmitter: rte_eal_init() returned error:" << rte_errno << "\n";

        }

        int16_t id = 0;
        int16_t totalPortCount = 0;

        // detecting available ports and adding them to the array
        // of available ports
        RTE_ETH_FOREACH_DEV(id) {

            port_ids[totalPortCount] = id; 

            totalPortCount++;

            if(totalPortCount > RTE_MAX_ETHPORTS) {

                std::cerr << "MDPublisher (DPDK):initTransmitter: totalPortCount exceeded RTE_MAX_ETHPORTS\n";
                rte_eal_cleanup();
                
                std::abort();
            }

        }


        return 0;

    }

}

namespace exchange {
    /**
    * @brief 
    */
    MDPublisher::MDPublisher(std::string ip, int port, std::string interface, int ttl, Logger *logger, 
        MarketUpdateLFQueue *MarketUpdateLFQueue) : _ip(ip), _interface(interface), _port(port), 
        _ttl(ttl), _logger(logger), _marketUpdateQueue(MarketUpdateLFQueue) {

        if (_logger == nullptr) {

            std::cerr << "MDPublisher::MDPublisher: _logger is nullptr\n";
            std::abort();
            return;

        } 
        
        if (_marketUpdateQueue == nullptr) {

            std::cerr << "MDPublisher::MDPublisher: _marketUpdateQueue is nullptr\n";
            std::abort();
            return;

        }

        if(ttl < 0) {
            std::cerr << "MDPublisher: ttl < 0\n";
            std::abort();
            return;
        }

    } 

    MDPublisher::~MDPublisher() {

        stopPublisherThread();

        _run = false;
    
    }

    /**
    * @brief inits UDP multicast socket for incremental market updates 
    */
    int MDPublisher::initUdpSocket() {

        // preventing double init if the socket 
        if (_fd >= 0)
            return _fd;

        in_addr group{};

        if (_port < 1 || _port > 65535 ||
            _ttl < 0 || _ttl > 255 ||
            inet_pton(AF_INET, _ip.c_str(), &group) != 1 ||
            !IN_MULTICAST(ntohl(group.s_addr))) {

            std::cerr << "MDPublisher: invalid multicast configuration\n";
            return -1;
        }

        // _interface = "lo", "eth0" etc.
        const std::string interfaceIp = socket.getInterfaceIp(_interface);
        in_addr localAddress{};

        if (inet_pton(AF_INET, interfaceIp.c_str(), &localAddress) != 1) {
            std::cerr << "MDPublisher: interface has no IPv4 address\n";
            return -1;
        }

        const int fd = ::socket(
            AF_INET,
            SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
            IPPROTO_UDP
        );

        if (fd < 0) {
            std::perror("MDPublisher: socket");
            return -1;
        }

        // Выбор интерфейса отправки multicast.
        if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF,
                       &localAddress, sizeof(localAddress)) == -1) {
            std::perror("MDPublisher: IP_MULTICAST_IF");
            ::close(fd);
            return -1;
        }

        if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL,
                       &_ttl, sizeof(_ttl)) == -1) {
            std::perror("MDPublisher: IP_MULTICAST_TTL");
            ::close(fd);
            return -1;
        }

        const unsigned char loop = 1;

        if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP,
                       &loop, sizeof(loop)) == -1) {
            std::perror("MDPublisher: IP_MULTICAST_LOOP");
            ::close(fd);
            return -1;
        }

        _fd = fd;
        return _fd;
    }

    /**
     * @brief cyclically drains the market update queue and sends the byte sequence 
     */
    void MDPublisher::runPublisherThread() {

        constexpr auto retry_timeout = std::chrono::milliseconds(100);

        while(_run || (_marketUpdateQueue -> getNextSlotToRead() != nullptr)) {

            marketDataTypeDef *slot = _marketUpdateQueue -> getNextSlotToRead();
            
            if(slot == nullptr)
                continue;

            std::array<uint8_t, marketDataStructSize> bytes 
                = MarketDataProtocolUtils::combineByteSequence(*slot);

            char *bytesChar = reinterpret_cast<char*>(bytes.data());
            
            // by which time we should resend the packet in case of a error
            const auto deadline = std::chrono::steady_clock::now() + retry_timeout;

            // sending data keeping in mind that we can catch EAGAIN, EWOULDBLOCK
            // or EINTR so we should save the packet until its successful transmission
            while(1) {

                ssize_t sent = socket.udpSend(_fd, bytesChar, marketDataStructSize, _port, _ip);

                const int error = errno;

                // succesfully sent the full packet - breaking the cycle 
                if(sent == static_cast<ssize_t>(bytes.size())) 
                    break;

                // checking if we can retry to send the packet
                const bool canRetry = (sent == -1) && (error == EWOULDBLOCK || error == EAGAIN || error == EINTR);

                if((canRetry) && (std::chrono::steady_clock::now() < deadline)) {

                    if(error != EINTR) {

                        std::this_thread::sleep_for(std::chrono::milliseconds(1));

                    }

                    continue;

                }

                std::cerr << "MDPublisher::runPublisherThread: datagram was not sent "; 
                
                if(sent == -1) 
                    std::cerr << strerror(error); 
                    
                std::cerr << "\n";

                _run = false;
                return;
        
            }

            _marketUpdateQueue -> updateReadIndex();

        }

    }

    /**
     * @brief
     */
    bool MDPublisher::startPublisherThread() {

        // checking if _fd is correct
        if(_fd < 0) {

            std::cerr << "MDPublisher::startPublisherThread: socket file descriptor is < 0\n";
            return false;

        }

        // preventing double-start of the thread
        if(_publisherThread.joinable()) {

            std::cerr << "MDPublisher::startPublisherThread: thread is already joinable\n";
            return false;

        }

        _run = true;

        try {

            _publisherThread = std::thread([this](){

                runPublisherThread();

            });

        }

        catch(const std::exception ex) {

            _run = false;
            std::cerr << "MDPublisher::startPublisherThread: caught an exception while creating a thread"
                << ex.what() << "\n";
            
            return false;

        }

        return true;

    }

    /**
     * @brief
     */
    bool MDPublisher::stopPublisherThread() {

        _run = false;

        if(_publisherThread.joinable())
            _publisherThread.join();

        if(_fd < 0)
            return true;


        // closing UDP socket
        int closed = close(_fd);
        _fd = -1;

        if(closed < 0) {

            std::cerr << "MDPublisher::stopPublisherThread: closing UDP socket failed\n";
            return false;

        }
            
        return true;

    }

}