// example that sends requests to the order gateway, gets responses 
// and prints the state of the limit order book
#include <iostream>
#include <memory>
#include "lock_free_queue.h"
#include "limit_order_book.h"
#include "matching_engine.h"

using namespace exchange;

int main() {

    std::cout << "Started order gateway example" << std::endl;

    ticker_id ticker = 1;

    Logger logger("order_gate_log.txt");
    logger.startLoggerThread();

    ClientReqLFQueue      requests_queue(256);
    ClientResponseLFQueue responses_queue(256);
    MarketUpdateLFQueue   market_update_queue(256);

    MatchingEngine engine(&market_update_queue, &requests_queue, &responses_queue, &logger);
    engine.start();

    std::unique_ptr<MEOrderBook> book_ptr = std::make_unique<MEOrderBook>(ticker, &engine, &logger);

    OrderGateway order_gateway("", "lo", 9000, 1, &logger, &responses_queue, &requests_queue);
    int sfd = order_gateway.initSocket();
    int efd = order_gateway.epollConfigure(sfd);

    std::cout << "socket fd: " << sfd << std::endl; 
    std::cout << "epoll fd: " << efd << std::endl;

    bool started = order_gateway.startOrderGatewayThread();

    std::cout << "started: " << started << std::endl;

    while(1) { }

    return 0;
    
}