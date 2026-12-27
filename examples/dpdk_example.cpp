#include <chrono>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <thread>
#include "limit_order_book.h"
#include "lock_free_queue.h"
#include "logger.h"
#include "md_protocol.h"
#include "md_publisher.h"
#include "matching_engine.h"
#include "order_gateway.h"

volatile sig_atomic_t running = 1;

using namespace exchange;

void sig_handler(int) {

    running = 0;

}

MarketUpdateLFQueue   marketUpdateQueue(256);
ClientResponseLFQueue clientResponseQueue(256);
ClientReqLFQueue      clientRequestQueue(256);

const std::string udp_src_ip = "192.0.2.1";
const std::string udp_dst_ip = "192.0.2.2";

const std::string udp_src_mac = "02:00:00:00:00:01";
const std::string udp_dst_mac = "02:00:00:00:00:02";

constexpr int udp_src_port = 9000;
constexpr int udp_dst_port = 9001;

int main(int argc, char **argv) {

    struct sigaction sa = { };

    sa.sa_handler = sig_handler;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, nullptr) < 0 || sigaction(SIGTERM, &sa, nullptr) < 0) {
        std::perror("sigaction");
        return 1;
    }

    std::cout << "DPDK example: starting application" << std::endl;

    Logger logger("dpdk_log.txt");
    logger.startLoggerThread();
    logger.log("main.cpp: starting application\n");
    std::cout << "DPDK example: logger started" << std::endl;

    exchange_dpdk::MDPublisher publisher(argc, argv, &logger, &marketUpdateQueue);
    if (publisher.setMacAddresses(udp_dst_mac, udp_src_mac) < 0) {
        std::cerr << "Invalid MAC addresses: " << udp_src_mac << " -> " << udp_dst_mac << '\n';
        return 1;
    }
    if (publisher.setIPv4Addresses(udp_dst_ip, udp_src_ip) < 0) {
        std::cerr << "Invalid IPv4 addresses: " << udp_src_ip << " -> " << udp_dst_ip << '\n';
        return 1;
    }
    if (publisher.setUDPPorts(udp_src_port, udp_dst_port) < 0) {
        std::cerr << "Invalid UDP ports: " << udp_src_port << " -> " << udp_dst_port << '\n';
        return 1;
    }
    if (publisher.initTransmitter() < 0)
        return 1;

    const unsigned int worker = rte_get_next_lcore(LCORE_ID_ANY, /*skip_main=*/1, /*wrap=*/0);
    if (worker >= RTE_MAX_LCORE) {
        std::cerr << "Publisher needs a worker lcore. Example: -l 0,1 --main-lcore=0\n";
        return 1;
    }

    OrderGateway order_gateway("127.0.0.1", "lo", 9000, 64, &logger, &clientResponseQueue, &clientRequestQueue);
    const int sfd = order_gateway.initSocket();
    if (sfd < 0) {
        std::cerr << "Failed to open TCP listener on 127.0.0.1:9000\n";
        return 1;
    }
    if (order_gateway.epollConfigure(sfd) < 0)
        return 1;

    if (const int rc = publisher.startPublisher(worker); rc < 0) {
        std::cerr << "Failed to start publisher on lcore " << worker << ": " << rc << '\n';
        return 1;
    }

    MatchingEngine matchingEngine(&marketUpdateQueue, &clientRequestQueue, &clientResponseQueue, &logger);
    matchingEngine.start();
    if (!order_gateway.startOrderGatewayThread()) {
        std::cerr << "Failed to start order gateway\n";
        return 1;
    }
    std::cout << "Ready for TCP orders on 127.0.0.1:9000; publisher lcore " << worker << std::endl;

    while (running)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::cout << "Shutting down DPDK example" << std::endl;
    order_gateway.stopOrderGatewayThread();
    matchingEngine.stop();
    if (const int rc = publisher.stopPublisher(); rc < 0) {
        std::cerr << "Failed to stop publisher: " << rc << '\n';
        return 1;
    }

    return 0;
}
