#include "md_publisher.h"

/**
 * @brief 
 */
MDPublisher::MDPublisher(std::string ip, int port, std::string interface, int ttl, Logger *_logger) {

    if(ttl < 0) {
        std::cerr << "MDPublisher: \n";
        return;
    }

    

} 

MDPublisher::~MDPublisher() {

    _run = false;
    
}

/**
 * @brief inits UDP multicast socket for incremental market updates 
 */
int MDPublisher::initUdpSocket() {

    Sockets socket;

    int fd = socket.createSocket(_ip, _interface, _port, true, false, false, _ttl, false, _logger);

    if(fd < 0) {

        std::cerr << ""
    }

}