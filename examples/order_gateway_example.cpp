// example that sends requests to the order gateway, gets responses 
// and prints the state of the limit order book
#include <chrono>
#include <iostream>
#include <memory>
#include <thread>
#include "limit_order_book.h"
#include "matching_engine.h"
#include "md_publisher.h"
#include <csignal>

using namespace exchange;

volatile sig_atomic_t running = 1;

void signal_handler(int signum) {

    running = 0;

}

void print(volatile sig_atomic_t *running, MEOrderBook* book_ptr) {

    std::cout << "Entered printer thread" << std::endl;

    while(running) {

        book_ptr -> print();
        std::this_thread::sleep_for(std::chrono::milliseconds(5000));

    }

    std::cout << "Quiting printer thread" << std::endl;

}

int main() {

    struct sigaction sa{};
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGINT, &sa, nullptr) != 0) {
        std::cerr << "Ошибка регистрации обработчика сигнала\n";
        return 1;
    }

    std::cout << "Started order gateway example" << std::endl;

    ticker_id ticker = 1;

    Logger logger("order_gate_log.txt");
    logger.startLoggerThread();

    ClientReqLFQueue      requests_queue(256);
    ClientResponseLFQueue responses_queue(256);
    MarketUpdateLFQueue   market_update_queue(256);

    MatchingEngine engine(&market_update_queue, &requests_queue, &responses_queue, &logger);
    engine.start();

    OrderGateway order_gateway("", "lo", 9000, 64, &logger, &responses_queue, &requests_queue);
    int sfd = order_gateway.initSocket();
    int efd = order_gateway.epollConfigure(sfd);

    MDPublisher publisher("239.1.1.1", 9001, "lo", 64, &logger, &market_update_queue);
    publisher.initUdpSocket();
    publisher.startPublisherThread();

    std::cout << "socket fd: " << sfd << std::endl; 
    std::cout << "epoll fd: " << efd << std::endl;

    bool started = order_gateway.startOrderGatewayThread();

    std::cout << "started: " << started << std::endl;

    while(running) {

        engine.printBook(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5000));

     }

    std::cout << "Terminating all" << std::endl;

    // terminating all threads
    engine.stop();
    order_gateway.stopOrderGatewayThread();
    publisher.stopPublisherThread();

    return 0;
    
}