#pragma once

#include "md_protocol.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/epoll.h>
#include "sockets.h"
#include <unistd.h>
#include <unordered_map>
#include "lock_free_queue.h"

namespace exchange {


    enum class clientResponseTypeEnum : uint8_t {

        INVALID         = 0, // in case the client's request is not valid
        ACCEPTED        = 1, // in case the client's request is valid and is being processed
        CANCELED        = 2, // in case it is impossible to process the order (not enough space in mempool)
        FILLED          = 3, // in case of executing a deal between passive and agressive order 
        CANCEL_REJECTED = 4, // in case it is impossible to cancel the request
        REJECTED        = 5  // if it is impossible to process or add the order to the book
                             // (e. g. the ticker_id is invalid or some fields are incorrect)

    };

    enum class clientRequestTypeEnum : uint8_t {

        INVALID  = 0,
        NEW      = 1,
        CANCEL   = 2

    };

    // (MEClientResponse according to the book)
    // this struct contains data that exchange transfers to clients 
    // in response to their orders
    struct clientResponseTypeDef {

        explicit clientResponseTypeDef();

        explicit clientResponseTypeDef(
            clientResponseTypeEnum _responseStatus,
            client_id _clientId,
            ticker_id _tickerId,
            order_id _marketOrderId,
            order_id _clientOrderId,
            side _sideValue,
            price _priceValue,
            quantity _qty,
            quantity _leavesQty) : 

            responseStatus(_responseStatus),
            clientId(_clientId),
            tickerId(_tickerId),
            marketOrderId(_marketOrderId),
            clientOrderId(_clientOrderId),
            sideValue(_sideValue),
            priceValue(_priceValue),
            qty(_qty),
            leavesQty(_leavesQty) { }

        clientResponseTypeEnum responseStatus;
        client_id clientId;
        ticker_id tickerId;
        order_id  marketOrderId;
        order_id  clientOrderId;
        side      sideValue;
        price     priceValue;
        quantity  qty;
        quantity  leavesQty;

        std::string toString();

    };

    // (MEClientRequest according to the book)
    // this struct represents the requests that clients 
    // send to the exchange server 
    struct clientRequestTypeDef {

        explicit clientRequestTypeDef();

        clientRequestTypeEnum requestType;
        client_id clientId;
        ticker_id tickerId;
        order_id  orderId;
        side      sideValue;
        price     priceValue;
        quantity  qty;

        std::string toString();

    };

    class OrderGateway final {
    public:

        OrderGateway(std::string ip, std::string interface, int port, int ttl, Logger *logger,
                        LockFreeQueue<clientResponseTypeDef> *responsesQueue, 
                        LockFreeQueue<clientRequestTypeDef> *requestsQueue);
        ~OrderGateway();

        static constexpr size_t CLIENT_RESPONSE_SIZE = 52;
        static constexpr size_t CLIENT_REQUEST_SIZE  = 36;

        /**
         * @brief sets _run as true and starts the _orderGatewayThread
         */
        bool startOrderGatewayThread();

        /**
         * @brief sets _run flag as false  
         */
        bool stopOrderGatewayThread();

        /**
         * @brief gets client's request represented as byte flow and converts it to the clientRequestTypeDef
         */
     
        clientRequestTypeDef deserializeClientRequest(std::array<uint8_t, CLIENT_REQUEST_SIZE> &req);

        /**
         * @brief gets response as clientResponseTypeDef and returns it as a byte flow
         */
        std::array<uint8_t, CLIENT_RESPONSE_SIZE> serializeClientResponse(clientResponseTypeDef &response);

        /**
         * @brief inititalizes a new socket and returns its file descriptor
         */
        int initSocket(); 

        /**
         * @brief configures epoll for order gateway
         */
        int epollConfigure(int socketFileDesc);

        /**
         * @brief cyclically checks for incoming connections, accepts them, 
         *        pushes requests to the queue and extracts responses from the queue
         */
        void runGateway();

    private:

        Sockets sockets;

        std::string _ip; // tIp for createSocket()
        std::string _interface; // interface for createSocket() 
        int _port; // port for createSocket
        int _ttl; // ttl for createSocket

        // event instance for epoll
        epoll_event _event{};

        // file descriptors of the listening socket and epoll
        int _socketFd = -1;
        int _epollFd  = -1;

        // utils for the order gateway thread 
        std::atomic<bool> _run = false;
        std::thread _orderGatewayThread;

        Logger *_logger;

        LockFreeQueue<clientResponseTypeDef> *_responsesQueue = nullptr;
        LockFreeQueue<clientRequestTypeDef> *_requestsQueue = nullptr;

        static const size_t RECV_VECT_SIZE = 64;
        static const size_t SEND_VECT_SIZE = 64;

        // struct that stores info about client's connection
        struct Connection { 

            int fd = -1;
            std::vector<uint8_t> sendBuf;
            std::vector<uint8_t> receivedBuf;
            size_t sentBytes = 0;
            bool readClosed = false;

        };

        // maps for storing connections 
        // and matching between client_ids and file descriptors
        std::unordered_map<int, Connection> _connectionsMap = {};
        std::unordered_map<client_id, int> _clientIdToFd = {}; 

        static const uint32_t MAX_EVENTS    = 64;
        static const uint32_t EPOLL_TIMEOUT = 10;

        // array of epoll_event structs (that contain .event
        // and .data)
        std::array<epoll_event, MAX_EVENTS> eventsArr = {};

        /**
         * @brief registers new connections in the epoll. 
         *        Returns file descriptor of the accepted connection, in case 
         *        of fault returns -1
         */
        int acceptConnections();
        
        /**
         * @brief gets mask and file descriptor of the socket, 
         *        reads data or writes data to the socket
         */
        void handleClientEvents(int fd, uint32_t mask);

        /**
         * @brief
         */
        void closeConnection(int fd);

        /**
         * @brief pushes client's request to the queue of requests
         */
        bool receiveClientRequests(int fd);

        /**
         * @brief 
         */
        bool sendClientResponses(int fd);

        /**
         * @brief gets client responses from the queue, serializes them and puts to the sendBuf
         *        of the Connection struct. The Connection is found by the clientId.
         */
        void drainClientResponses();

    };

}