#include "order_gateway.h"

exchange::clientResponseTypeDef::clientResponseTypeDef() :  
    clientId(CLIENT_ID_INVALID), tickerId(TICKER_ID_INVALID), marketOrderId(ORDER_ID_INVALID), 
    clientOrderId(ORDER_ID_INVALID), sideValue(side::INVALID), priceValue(PRICE_INVALID), 
    qty(QUANTITY_INVALID), leavesQty(QUANTITY_INVALID), responseStatus(clientResponseTypeEnum::INVALID) { }

std::string exchange::clientResponseTypeDef::toString() {

    // to fix
    return "";

}

exchange::clientRequestTypeDef::clientRequestTypeDef() : 
    requestType(clientRequestTypeEnum::INVALID), clientId(CLIENT_ID_INVALID), tickerId(TICKER_ID_INVALID), orderId(ORDER_ID_INVALID),
    sideValue(side::INVALID), priceValue(PRICE_INVALID), qty(QUANTITY_INVALID) { }

std::string exchange::clientRequestTypeDef::toString() {

    // to fix
    return "";

}

namespace exchange {

    OrderGateway::OrderGateway(std::string ip, std::string interface, int port, int ttl, Logger *logger, 
        LockFreeQueue<clientResponseTypeDef> *responsesQueue, 
        LockFreeQueue<clientRequestTypeDef> *requestsQueue) : 
        _ip(ip), _interface(interface),  _port(port), _ttl(ttl), _logger(logger) { 

            if((responsesQueue == nullptr) || (requestsQueue == nullptr)) {

                std::cerr << "OrderGateway::OrderGateway: one of the queues is nullptr" << std::endl;
                std::abort();
                
            }

            if(_logger == nullptr) {

                std::cerr << "OrderGateway::OrderGateway:logger is nullptr" << std::endl;
                std::abort();

            }

            _requestsQueue = requestsQueue;
            _responsesQueue = responsesQueue;

        }

    OrderGateway::~OrderGateway() { 

        stopOrderGatewayThread();

    }

    /**
     * @brief opens listening TCP non-blocking socket an returns its file descriptor
     */
    int OrderGateway::initSocket() {

        // opening listening socket 
        int socketFileDesc = sockets.createSocket(_ip, _interface, _port, false, false, true, _ttl, false, _logger);

        _socketFd = socketFileDesc;

        return socketFileDesc;

    }

    /**
     * @brief configures epoll for order gateway and returns epoll file descriptor
     */
    int OrderGateway::epollConfigure(int socketFileDesc) {

        // creating epoll instance and getting its file descriptor 
        // we pass EPOLL_CLOEXEC flag so the epollFd is closed when exec() is called
        // so this epoll instance will not be obtained by the child process
        const int epollFd = epoll_create1(EPOLL_CLOEXEC);

        if(epollFd < 0) {

            std::cerr << "OrderGateway::epollConfigure:error creating epoll file descriptor" << std::endl;
            _logger -> log("OrderGateway::epollConfigure:error creating epoll file descriptor\n");
            return -1;

        }

        // we set EPOLLIN since we make a listening socket and we 
        // ready to accept the incoming connection
        _event.events  = EPOLLIN;
        _event.data.fd = socketFileDesc;

        // register socketFileDesc in epoll 
        // we pass the EPOLL_CTL_ADD flag cause' we add new FD to the epoll
        int registerStatus = epoll_ctl(epollFd, EPOLL_CTL_ADD, socketFileDesc, &_event);

        if(registerStatus < 0) {

            std::cerr << "OrderGateway::epollConfigure:adding socket file descriptor in epoll failed" << std::endl;
            _logger -> log("OrderGateway::epollConfigure:adding socket file descriptor in epoll failed\n");

            close(epollFd);

            return -1;

        }

        _epollFd = epollFd;

        return epollFd;

    }

    /**
     * @brief cyclically checks for incoming connections, accepts them, 
     *     pushes requests to the queue and extracts responses from the queue
     */
    void OrderGateway::runGateway() {

        if(_epollFd < 0) {

            std::cerr << "OrderGateway::runGateway:_epollFd < 0. Aborting application" << std::endl;
            _run = false;
            std::abort();

        }

        else if(_socketFd < 0) {

            std::cerr << "OrderGateway::runGateway:_socketFd < 0. Aborting application" << std::endl;
            _run = false;
            std::abort();

        }

        // std::cout << "OrderGateway::runGateway: _run: " << _run << std::endl;

        while(_run) {

            // getting number of file descriptors that have data to read
            int readyFds = epoll_wait(_epollFd, eventsArr.data(), MAX_EVENTS, EPOLL_TIMEOUT);

            if (readyFds <  0) {

                // got an interrupt
                if(errno == EINTR)
                    continue;

                std::cerr << "OrderGateway::runGateway: epoll_wait returned -1. Aboritng" << std::endl;
                _run = false;
                std::abort();

            }

            // processing all available descriptors
            for(int i = 0; i < readyFds; ++i) {

                const int fd = eventsArr[i].data.fd;

                // getting a bit mask to get an event 
                const uint32_t mask = eventsArr[i].events;

                // we got an event on the listening socket
                if(fd == _socketFd) { 

                    // if we get a error with epoll or connection failure we stop the order gateway
                    // EPOLLERR stands for the file descriptor error 
                    // EPOLLHUP stands for the connection break
                    if(mask & (EPOLLERR | EPOLLHUP)) {

                        _run = false;
                        _logger -> log("OrderGateway::runGateway: got a EPOLLERR or EPOLLHUP\n");
                        std::cerr << "OrderGateway::runGateway: got a EPOLLERR or EPOLLHUP" << std::endl;

                        std::abort();

                    }

                    // we got a new data on the listening socket, thus we have new clients
                    // whose connections we are gonna accept
                    if(mask & EPOLLIN) {

                        if(acceptConnections() == -1) {
                            std::cerr << "OrderGateway::runGateway: acceptConnections returned -1" << std::endl;
                            break;
                        }

                    }

                    continue;


                }

                handleClientEvents(fd, mask);

            }

            if(!_run)
                break;

            drainClientResponses();
 
        }

        // std::cout << "OrderGateway::runGateway: quit" << std::endl;

    }

    /**
    * @brief registers new connections in the epoll. 
    *        Returns file descriptor of the accepted connection, in case 
    *        of fault returns -1
    */
    int OrderGateway::acceptConnections() {

        int clientFd = -1;

        // accepting one connection (we set NONBLOCK to make the socket non-blocking and
        // CLOEXEC to make this fd to be closed if this process calls exec())
        do {
            clientFd = accept4(_socketFd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        }

        while(clientFd == -1 && errno == EINTR);

        if(clientFd == -1) {

            return -1;

        }

        // disabling Nagles's algorithm
        const int one = 1;
        if(setsockopt(clientFd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == -1) {

            std::cerr << "OrderGateway::acceptConnections(): TCP_NODELAY failed" << std::endl;
            close(clientFd);
            return -1;

        }

        // adding the fd to the epoll
        epoll_event event{};
        // we register this socket fd in epoll. The epoll will be raised
        // if there is incoming data or the connection was broken
        event.events  = EPOLLIN | EPOLLRDHUP;
        event.data.fd = clientFd;

        if(epoll_ctl(_epollFd, EPOLL_CTL_ADD, clientFd, &event) < 0) {

            std::cerr << "OrderGateway::acceptConnections(): EPOLL_CTL_ADD failed" << std::endl;
            close(clientFd);
            return -1;

        }

        Connection connection;
        connection.fd = clientFd; 

        // adding the connection to the map
        try {

            // dynamic memory allocation - bad
            connection.sendBuf.reserve(SEND_VECT_SIZE);
            connection.receivedBuf.reserve(RECV_VECT_SIZE); 

            _connectionsMap.try_emplace(clientFd, std::move(connection)); 

        } 

        catch (const std::exception ex) {

            std::cerr << "OrderGateway::acceptConnections(): adding to _connectionsMap failed" << std::endl;
            // de-register in the epoll
            epoll_ctl(_epollFd, EPOLL_CTL_DEL, clientFd, nullptr);

            close(clientFd);
            return -1;

        }

        // _connectionsMap.at(clientFd) = connection;

        return clientFd;

    }

    void OrderGateway::handleClientEvents(int fd, uint32_t mask) {

        // if there is no connection in the connections map (it could have been deleted)
        if (_connectionsMap.find(fd) == _connectionsMap.end()) {
            return;
        }

        if (mask & EPOLLERR) {
            int socketError = 0;
            socklen_t length = sizeof(socketError);

            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &socketError, &length) == -1) {

                std::perror("OrderGateway::handleClientEvents: SO_ERROR");

            } 
            else if (socketError != 0) {

                std::cerr << "OrderGateway::handleClientEvents: fd=" << fd 
                    << ": " << std::strerror(socketError) << std::endl;

            }

            closeConnection(fd);
            return;
        }

        // if the connection is being closed 
        // we should process the data that left in the socket
        if (mask & (EPOLLIN | EPOLLRDHUP | EPOLLHUP)) {
            if (!receiveClientRequests(fd)) {

                closeConnection(fd);
                return;

            }
        }

        // complete break up of the connection
        if (mask & EPOLLHUP) {

            closeConnection(fd);
            return;

        }

        // the signal of the socket to be ready 
        // to get data without lock
        if (mask & EPOLLOUT) {
            
            if (!sendClientResponses(fd)) {
                closeConnection(fd);
                return;
            }

        }
    }

    /**
     * @brief receives client request, decodes them and pushes them to the requests queue.
     *        If the request is the first request from the client, we should put clientId
     *        to the _clientIdToFd map. 
     */
    bool OrderGateway::receiveClientRequests(int fd) { 

        // obtaining a Connection instance by its fd
        std::unordered_map<int, Connection>::iterator it = _connectionsMap.find(fd);

        if(it == _connectionsMap.end())
            return false;

        auto &connection = it -> second;

        if(connection.readClosed == true)
            return true;

        std::array<uint8_t, CLIENT_REQUEST_SIZE> buf = {};

        while(true) {

            const ssize_t bytesRead = recv(fd, buf.data(), CLIENT_REQUEST_SIZE, 0);

            // Save only the bytes actually received, up to CLIENT_REQUEST_SIZE.
            if(bytesRead > 0) {

                // pushing received bytes to the Connection instance  
                connection.receivedBuf.insert(
                    connection.receivedBuf.end(),
                    buf.begin(),
                    buf.begin() + bytesRead
                );

                // if we have obtained one or more than one frame 
                while(connection.receivedBuf.size() >= CLIENT_REQUEST_SIZE) {

                    std::array<uint8_t, CLIENT_REQUEST_SIZE> frame{};

                    // copying bytes from the Connection instance to the frame {}
                    std::copy_n(connection.receivedBuf.begin(), CLIENT_REQUEST_SIZE, frame.begin());

                    const auto request = deserializeClientRequest(frame);

                    client_id clientId = request.clientId;

                    if(clientId == CLIENT_ID_INVALID) {

                        _logger -> log("OrderGateway::receiveClientRequests:got an invalid clientId\n");
                        return false;

                    }

                    // if we got an invalid request
                    if((request.requestType != clientRequestTypeEnum::NEW) && 
                        (request.requestType != clientRequestTypeEnum::CANCEL)) {

                        _logger -> log("OrderGateway::receiveClientRequests:got an invalid request\n");
                        return false;

                    }
                    

                    // checking if this request is the first request of the client
                    if(_clientIdToFd.find(clientId) == _clientIdToFd.end()) {

                        // it is the first request of this client: we should put it to the 
                        // _clientIdToFd map
                        try {_clientIdToFd.try_emplace(request.clientId, fd);}
                        catch (std::exception ex) {

                            std::cerr << "OrderGateway::receiveClientRequests: failed to emplace the clientId to the _clientIdToFd\n";
                            return false;

                        }

                    }

                    // checking if the clientId from _clientIdToFd matches with clientId in _connectionsMap
                    std::unordered_map<client_id, int>::iterator clientIdFdIt = _clientIdToFd.find(clientId);
                    if(clientIdFdIt -> second != it -> second.fd) {

                        std::cerr << "OrderGateway::receiveClientRequests: clientId in _connectionsMap does not match\
                            with clientId in _clientIdToFd map\n";

                        return false;

                    }

                    // pushing the frame to the requestsQueue:
                    clientRequestTypeDef *slot = _requestsQueue -> getNextSlotToWrite();

                    if(slot == nullptr) {

                        std::cerr << "OrderGateway::receiveClientRequests:requests queue slot is nullptr" << std::endl;
                        return false;

                    }

                    *slot = request;
                    _requestsQueue -> updateWriteIndex();

                    // removing the frame from the bytes array because we 
                    // pushed it to the matching engine
                    connection.receivedBuf.erase(connection.receivedBuf.begin(), 
                        connection.receivedBuf.begin() + CLIENT_REQUEST_SIZE);

                }

                continue;

            }

            // The client completed transmission. Keep the socket open for replies.
            if(bytesRead == 0) {

                // EOF with an incomplete frame is a protocol error.
                if(!connection.receivedBuf.empty()) {

                    std::cerr << "OrderGateway::receiveClientRequests: incomplete frame" << std::endl;
                    return false;

                }

                connection.readClosed = true;

                epoll_event event{};
                event.data.fd = fd;

                // Disable read events; retain write events for pending replies.
                if (static_cast<size_t>(connection.sentBytes) < connection.sendBuf.size()) {

                    event.events = EPOLLOUT;

                }

                if(epoll_ctl(_epollFd, EPOLL_CTL_MOD, fd, &event) == -1) {

                    std::cerr << "OrderGateway::receiveClientRequests: epoll_ctl error" << std::endl;
                    return false;

                }

                return true;

            }

            // bytesRead == -1: inspect errno only after a failed recv().
            if(errno == EINTR)
                continue;

            if(errno == EAGAIN || errno == EWOULDBLOCK)
                return true;

            std::cerr << "OrderGateway: recv error" << std::endl;
            return false;

        }

    }

    /**
     * @brief send client response by the certain file descriptor.
     *        The response is got from the connection.sentBytes. This field
     *        is filled via drainClientResponses
     */
    bool exchange::OrderGateway::sendClientResponses(int fd) {
        auto it = _connectionsMap.find(fd);

        if (it == _connectionsMap.end()) { return false; }

        auto& connection = it -> second;

        if (connection.sentBytes > connection.sendBuf.size()) {
            std::cerr << "OrderGateway::sendClientResponses: invalid send offset\n";
            return false;
        }

        // if the 
        while (connection.sentBytes < connection.sendBuf.size()) {
            const ssize_t bytesSent = send(
                fd,
                connection.sendBuf.data() + connection.sentBytes,
                connection.sendBuf.size() - connection.sentBytes,
                MSG_NOSIGNAL
            );

            if (bytesSent > 0) {
                connection.sentBytes += static_cast<size_t>(bytesSent);
                continue;
            }

            if (bytesSent == -1) {
                if (errno == EINTR) {
                    continue;
                }

                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    // Продолжим отправку после EPOLLOUT.
                    break;
                }

                std::perror("OrderGateway::sendClientResponses: send");
                return false;
            }

            // Для непустого исходящего диапазона нет прогресса.
            std::cerr << "OrderGateway::sendClientResponses: ""send returned zero\n";
            return false;
        }

        const bool hasPendingData = connection.sentBytes < connection.sendBuf.size();

        if (!hasPendingData) {
            connection.sendBuf.clear();
            connection.sentBytes = 0;
        }

        epoll_event event{};
        event.data.fd = fd;
        event.events = connection.readClosed ? 0 : static_cast<uint32_t>(EPOLLIN | EPOLLRDHUP);

        if (hasPendingData) {
            event.events |= EPOLLOUT;
        }

        if (epoll_ctl(_epollFd, EPOLL_CTL_MOD, fd, &event) == -1) {
            std::perror("OrderGateway::sendClientResponses: epoll_ctl");
            return false;
        }

        return true;
    }

    /**
     * @brief closes connection by the certain file descriptor
     */
    void exchange::OrderGateway::closeConnection(int fd) {

        auto connectionIt = _connectionsMap.find(fd);

        // Повторное закрытие уже удалённого соединения ничего не делает.
        if (connectionIt == _connectionsMap.end()) 
            return;

        if (_epollFd >= 0) {
            if (epoll_ctl(_epollFd, EPOLL_CTL_DEL, fd, nullptr) == -1)

                std::perror("OrderGateway::closeConnection: epoll_ctl");

        }

        // Удаляем все привязки клиентов к этому соединению.
        for (auto it = _clientIdToFd.begin(); it != _clientIdToFd.end();) {

            if (it->second == fd) 
                it = _clientIdToFd.erase(it);   
            else
                ++it;
        
        }

        if (close(fd) == -1)
            std::perror("OrderGateway::closeConnection: close");


        _connectionsMap.erase(connectionIt);

    }

    /**
     * @brief 
     */
    clientRequestTypeDef OrderGateway::deserializeClientRequest(std::array<uint8_t, CLIENT_REQUEST_SIZE>& req) {

        clientRequestTypeDef request{};

        if (req[0] != 0xAA || req[35] != 0xFF) {
            return request; // requestType == INVALID
        }

        std::array<uint8_t, 4> temp4{};
        std::array<uint8_t, 8> temp8{};

        request.requestType = std::bit_cast<clientRequestTypeEnum>(req[1]);

        // clientId: байты 2..5
        std::copy_n(req.begin() + 2, 4, temp4.begin());
        request.clientId = std::bit_cast<client_id>(temp4);

        // tickerId: байты 6..9
        std::copy_n(req.begin() + 6, 4, temp4.begin());
        request.tickerId = std::bit_cast<ticker_id>(temp4);

        // orderId: байты 10..17
        std::copy_n(req.begin() + 10, 8, temp8.begin());
        request.orderId = std::bit_cast<order_id>(temp8);

        // sideValue: байт 18
        request.sideValue = std::bit_cast<side>(req[18]);

        // priceValue: байты 19..26
        std::copy_n(req.begin() + 19, 8, temp8.begin());
        request.priceValue = std::bit_cast<price>(temp8);

        // qty: байты 27..34
        std::copy_n(req.begin() + 27, 8, temp8.begin());
        request.qty = std::bit_cast<quantity>(temp8);

        return request;
    }

    /**
     * @brief
     */
     std::array<uint8_t, OrderGateway::CLIENT_RESPONSE_SIZE> OrderGateway::serializeClientResponse(clientResponseTypeDef& response) {

        std::array<uint8_t, CLIENT_RESPONSE_SIZE> combined{};
        std::array<uint8_t, 4> temp4{};
        std::array<uint8_t, 8> temp8{};

        combined[0] = 0xAA;

        // responseStatus: байт 1
        combined[1] = std::bit_cast<uint8_t>(response.responseStatus);

        // clientId: байты 2..5
        temp4 = std::bit_cast<std::array<uint8_t, 4>>(response.clientId);
        std::copy(temp4.begin(), temp4.end(), combined.begin() + 2);

        // tickerId: байты 6..9
        temp4 = std::bit_cast<std::array<uint8_t, 4>>(response.tickerId);
        std::copy(temp4.begin(), temp4.end(), combined.begin() + 6);

        // marketOrderId: байты 10..17
        temp8 = std::bit_cast<std::array<uint8_t, 8>>(response.marketOrderId);
        std::copy(temp8.begin(), temp8.end(), combined.begin() + 10);

        // clientOrderId: байты 18..25
        temp8 = std::bit_cast<std::array<uint8_t, 8>>(response.clientOrderId);
        std::copy(temp8.begin(), temp8.end(), combined.begin() + 18);

        // sideValue: байт 26
        combined[26] = std::bit_cast<uint8_t>(response.sideValue);

        // priceValue: байты 27..34
        temp8 = std::bit_cast<std::array<uint8_t, 8>>(response.priceValue);
        std::copy(temp8.begin(), temp8.end(), combined.begin() + 27);

        // qty: байты 35..42
        temp8 = std::bit_cast<std::array<uint8_t, 8>>(response.qty);
        std::copy(temp8.begin(), temp8.end(), combined.begin() + 35);

        // leavesQty: байты 43..50
        temp8 = std::bit_cast<std::array<uint8_t, 8>>(response.leavesQty);
        std::copy(temp8.begin(), temp8.end(), combined.begin() + 43);

        combined[51] = 0xFF;

        return combined;
    }

    /**
     * @brief gets client responses from the queue and matches them with file descriptor of the corresponding 
     *        socket using _clientIdToFd map.
     */
    void OrderGateway::drainClientResponses() {

        // draining responses queue 
        while (auto* response = _responsesQueue -> getNextSlotToRead()) {

            const auto route = _clientIdToFd.find(response -> clientId);

            if (route == _clientIdToFd.end()) {
                // if this client has no active connection
                // we should skip this cycle iteration
                _logger -> log("OrderGateway::drainClientResponses: client disconnected\n");
                _responsesQueue -> updateReadIndex();
                continue;
            }

            const int fd = route -> second;

            // getting connection iterator that matches current fd
            auto connectionIt = _connectionsMap.find(fd);

            if (connectionIt == _connectionsMap.end()) {
                _logger->log("OrderGateway::drainClientResponses: connection not found\n");
                _responsesQueue -> updateReadIndex();
                continue;
            }

            // converting the client response to the byte flow
            auto bytes = serializeClientResponse(*response);
            auto& connection = connectionIt -> second;

            // putting obtained bytes to the sendBuf in the connection instance
            connection.sendBuf.insert(connection.sendBuf.end(), bytes.begin(), bytes.end());

            _responsesQueue->updateReadIndex();

            if (!sendClientResponses(fd))
                    closeConnection(fd);

        }
    }

    /**
     * @brief
     */
    bool OrderGateway::startOrderGatewayThread() {

        // preventing the double start of the thread
        if(_orderGatewayThread.joinable())
            return false;

        _run = true;

        try { 

            while(_run == false) { }

            _orderGatewayThread = std::thread([this](){

                runGateway();

            });
        }

        catch (const std::exception ex) {

            _run = false;

            std::cerr << "OrderGateway::startOrderGatewayThread:caught an exception\n";
            _logger -> log("OrderGateway::startOrderGatewayThread:caught an exception\n");

            return false;

        }

        return true;

    }

    /**
     * @brief
     */
    bool OrderGateway::stopOrderGatewayThread() {

        _run = false;

        if(_orderGatewayThread.joinable())
            _orderGatewayThread.join();

        // cleaning maps, sockets
        while(!_connectionsMap.empty()) {

            closeConnection(_connectionsMap.begin() -> first);
        }

        _clientIdToFd.clear();

        if(_socketFd >= 0) {

            close(_socketFd);
            _socketFd = -1;
        }

        if(_epollFd >= 0) {

            close(_epollFd);
            _epollFd = -1;

        }

        return true;

    }


}
