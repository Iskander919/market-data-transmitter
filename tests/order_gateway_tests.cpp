#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gtest/gtest.h>

#include "order_gateway.h"

namespace {

using namespace exchange;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using RequestFrame = std::array<uint8_t, 36>;
using ResponseFrame = std::array<uint8_t, 52>;

constexpr auto IO_TIMEOUT = 2s;
constexpr auto QUIET_INTERVAL = 100ms;

static_assert(OrderGateway::CLIENT_REQUEST_SIZE == 36);
static_assert(OrderGateway::CLIENT_RESPONSE_SIZE == 52);
static_assert(std::endian::native == std::endian::little ||
              std::endian::native == std::endian::big);

class SocketHandle {
public:
    explicit SocketHandle(int fd) : fd_(fd) {}
    ~SocketHandle() {
        if (fd_ >= 0) {
            close(fd_);
        }
    }

    SocketHandle(const SocketHandle&) = delete;
    SocketHandle& operator=(const SocketHandle&) = delete;
    SocketHandle(SocketHandle&& other) noexcept
        : fd_(std::exchange(other.fd_, -1)) {}
    SocketHandle& operator=(SocketHandle&&) = delete;

private:
    int fd_;
};

std::runtime_error socketError(const char* operation) {
    return std::runtime_error(std::string(operation) + ": " + std::strerror(errno));
}

// Ожидание ограничено общим deadline; ошибки и EOF также будят poll().
bool waitForSocket(int fd, short events, Clock::time_point deadline) {
    while (Clock::now() < deadline) {
        pollfd descriptor{fd, events, 0};
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
            deadline - Clock::now());
        const int timeout = static_cast<int>(std::max<int64_t>(1, remaining.count()));
        const int result = poll(&descriptor, 1, timeout);

        if (result > 0) {
            if (descriptor.revents & POLLNVAL) {
                throw std::runtime_error("poll: invalid socket");
            }
            return (descriptor.revents & (events | POLLERR | POLLHUP)) != 0;
        }
        if (result == 0) {
            return false;
        }
        if (errno != EINTR) {
            throw socketError("poll");
        }
    }
    return false;
}

void sendBytes(int fd, std::span<const uint8_t> bytes) {
    const auto deadline = Clock::now() + IO_TIMEOUT;
    size_t sent = 0;

    while (sent < bytes.size()) {
        const ssize_t count = send(fd, bytes.data() + sent,
                                   bytes.size() - sent, MSG_NOSIGNAL);
        if (count > 0) {
            sent += static_cast<size_t>(count);
            continue;
        }
        if (count == -1 && errno == EINTR) {
            continue;
        }
        if (count == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!waitForSocket(fd, POLLOUT, deadline)) {
                throw std::runtime_error("timeout sending request");
            }
            continue;
        }
        if (count == -1) {
            throw socketError("send");
        }
        throw std::runtime_error("send returned zero");
    }
}

std::vector<uint8_t> receiveBytes(int fd, size_t size) {
    const auto deadline = Clock::now() + IO_TIMEOUT;
    std::vector<uint8_t> bytes(size);
    size_t received = 0;

    while (received < size) {
        const ssize_t count = recv(fd, bytes.data() + received, size - received, 0);
        if (count > 0) {
            received += static_cast<size_t>(count);
            continue;
        }
        if (count == 0) {
            throw std::runtime_error("connection closed before complete response");
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!waitForSocket(fd, POLLIN, deadline)) {
                throw std::runtime_error("timeout receiving response: got " +
                                         std::to_string(received) + " of " +
                                         std::to_string(size) + " bytes");
            }
            continue;
        }
        throw socketError("recv");
    }
    return bytes;
}

bool waitForPeerClose(int fd) {
    const auto deadline = Clock::now() + IO_TIMEOUT;
    uint8_t byte = 0;

    while (Clock::now() < deadline) {
        const ssize_t count = recv(fd, &byte, 1, 0);
        if (count == 0 || (count == -1 && errno == ECONNRESET)) {
            return true;
        }
        if (count > 0) {
            return false; // В этом сценарии никаких байтов ответа не ожидается.
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            throw socketError("recv waiting for close");
        }
        if (!waitForSocket(fd, POLLIN, deadline)) {
            return false;
        }
    }
    return false;
}

template <typename Predicate>
bool waitUntil(Predicate predicate, Clock::duration timeout) {
    const auto deadline = Clock::now() + timeout;
    do {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    } while (Clock::now() < deadline);
    return predicate();
}

// Независимый от gateway код тестового клиента. Протокол использует native endian.
template <size_t Size, typename T>
void putField(std::array<uint8_t, Size>& frame, size_t offset, const T& value) {
    std::memcpy(frame.data() + offset, &value, sizeof(value));
}

RequestFrame encodeRequest(const clientRequestTypeDef& request) {
    RequestFrame frame{};
    frame[0] = 0xAA;
    frame[1] = static_cast<uint8_t>(request.requestType);
    putField(frame, 2, request.clientId);
    putField(frame, 6, request.tickerId);
    putField(frame, 10, request.orderId);
    frame[18] = static_cast<uint8_t>(request.sideValue);
    putField(frame, 19, request.priceValue);
    putField(frame, 27, request.qty);
    frame[35] = 0xFF;
    return frame;
}

ResponseFrame expectedResponse(const clientResponseTypeDef& response) {
    ResponseFrame frame{};
    frame[0] = 0xAA;
    frame[1] = static_cast<uint8_t>(response.responseStatus);
    putField(frame, 2, response.clientId);
    putField(frame, 6, response.tickerId);
    putField(frame, 10, response.marketOrderId);
    putField(frame, 18, response.clientOrderId);
    frame[26] = static_cast<uint8_t>(response.sideValue);
    putField(frame, 27, response.priceValue);
    putField(frame, 35, response.qty);
    putField(frame, 43, response.leavesQty);
    frame[51] = 0xFF;
    return frame;
}

template <size_t Size>
std::array<uint8_t, Size> nativeFrame(
    std::array<uint8_t, Size> littleEndianFrame,
    std::initializer_list<std::pair<size_t, size_t>> fields) {
    if constexpr (std::endian::native == std::endian::big) {
        for (const auto& [offset, size] : fields) {
            std::reverse(littleEndianFrame.begin() + offset,
                         littleEndianFrame.begin() + offset + size);
        }
    }
    return littleEndianFrame;
}

clientRequestTypeDef makeRequest(client_id clientId, order_id orderId) {
    clientRequestTypeDef request{};
    request.requestType = clientRequestTypeEnum::NEW;
    request.clientId = clientId;
    request.tickerId = 1;
    request.orderId = orderId;
    request.sideValue = side::BUY;
    request.priceValue = 105;
    request.qty = 7;
    return request;
}

clientResponseTypeDef makeResponse(const clientRequestTypeDef& request) {
    return clientResponseTypeDef{
        clientResponseTypeEnum::ACCEPTED, request.clientId, request.tickerId,
        9001, request.orderId, request.sideValue, request.priceValue, 0, request.qty
    };
}

void expectRequest(const clientRequestTypeDef& actual,
                   const clientRequestTypeDef& expected) {
    EXPECT_EQ(actual.requestType, expected.requestType);
    EXPECT_EQ(actual.clientId, expected.clientId);
    EXPECT_EQ(actual.tickerId, expected.tickerId);
    EXPECT_EQ(actual.orderId, expected.orderId);
    EXPECT_EQ(actual.sideValue, expected.sideValue);
    EXPECT_EQ(actual.priceValue, expected.priceValue);
    EXPECT_EQ(actual.qty, expected.qty);
}

class OrderGatewayTest : public ::testing::Test {
protected:
    // Тест — единственный потребитель requests и производитель responses.
    // Настоящий matching engine не запускается; переполнение не моделируется.
    LockFreeQueue<clientRequestTypeDef> requests_{128};
    LockFreeQueue<clientResponseTypeDef> responses_{128};
    Logger logger_{"/dev/null"};
    std::unique_ptr<OrderGateway> gateway_;
    std::vector<SocketHandle> clients_;
    sockaddr_in serverAddress_{};
    int listenerFd_ = -1;
    int epollFd_ = -1;

    void SetUp() override {
        gateway_ = std::make_unique<OrderGateway>(
            "127.0.0.1", "lo", 0, 0, &logger_, &responses_, &requests_);
    }

    void TearDown() override {
        // Закрываем peers до join: оборванный тест не оставляет активного отправителя.
        clients_.clear();
        gateway_.reset();
    }

    void startGateway() {
        listenerFd_ = gateway_->initSocket();
        if (listenerFd_ == -1) {
            throw socketError("initSocket");
        }
        socklen_t addressSize = sizeof(serverAddress_);
        if (getsockname(listenerFd_, reinterpret_cast<sockaddr*>(&serverAddress_),
                        &addressSize) == -1) {
            throw socketError("getsockname");
        }
        epollFd_ = gateway_->epollConfigure(listenerFd_);
        if (epollFd_ == -1) {
            throw socketError("epollConfigure");
        }
        if (!gateway_->startOrderGatewayThread()) {
            throw std::runtime_error("gateway thread did not start");
        }
    }

    int connectClient() {
        const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd == -1) {
            throw socketError("socket");
        }
        clients_.emplace_back(fd);
        const int one = 1;
        if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) == -1) {
            throw socketError("TCP_NODELAY");
        }
        if (connect(fd, reinterpret_cast<const sockaddr*>(&serverAddress_),
                    sizeof(serverAddress_)) == -1) {
            if (errno != EINPROGRESS) {
                throw socketError("connect");
            }
            if (!waitForSocket(fd, POLLOUT, Clock::now() + IO_TIMEOUT)) {
                throw std::runtime_error("timeout connecting client");
            }
            int error = 0;
            socklen_t size = sizeof(error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == -1) {
                throw socketError("SO_ERROR");
            }
            if (error != 0) {
                throw std::runtime_error(std::string("connect: ") + std::strerror(error));
            }
        }
        return fd;
    }

    std::vector<clientRequestTypeDef> takeRequests(size_t count) {
        std::vector<clientRequestTypeDef> result;
        waitUntil([&] {
            while (result.size() < count) {
                auto* request = requests_.getNextSlotToRead();
                if (request == nullptr) {
                    break;
                }
                result.push_back(*request);
                requests_.updateReadIndex();
            }
            return result.size() == count;
        }, IO_TIMEOUT);
        return result;
    }

    bool noRequestsFor(Clock::duration timeout = QUIET_INTERVAL) {
        return !waitUntil([&] {
            return requests_.getNextSlotToRead() != nullptr;
        }, timeout);
    }

    void publishResponse(const clientResponseTypeDef& response) {
        *responses_.getNextSlotToWrite() = response;
        responses_.updateWriteIndex();
    }

    void expectResponse(int fd, const clientResponseTypeDef& response) {
        const auto expected = expectedResponse(response);
        EXPECT_EQ(receiveBytes(fd, expected.size()),
                  std::vector<uint8_t>(expected.begin(), expected.end()));
    }
};

// Проверяет декодер. Вход: эталонный кадр NEW/CANCEL с разными байтами полей
// и отрицательной ценой. Ожидается точное восстановление всех значений.
TEST_F(OrderGatewayTest, DecodesNewAndCancelRequests) {
    const auto golden = nativeFrame(RequestFrame{
        0xAA, 0x01,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x08,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0xFF,
        0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x08,
        0xFF
    }, {{2, 4}, {6, 4}, {10, 8}, {19, 8}, {27, 8}});

    auto expected = makeRequest(0x44332211, 0x0807060504030201ULL);
    expected.tickerId = 0x08776655;
    expected.sideValue = side::SELL;
    expected.priceValue = -2;
    expected.qty = 0x0870605040302010ULL;

    for (auto type : {clientRequestTypeEnum::NEW, clientRequestTypeEnum::CANCEL}) {
        SCOPED_TRACE(static_cast<int>(type));
        auto frame = golden;
        frame[1] = static_cast<uint8_t>(type);
        expected.requestType = type;
        expectRequest(gateway_->deserializeClientRequest(frame), expected);
    }
}

// Проверяет маркеры. Вход: кадр с испорченным первым либо последним байтом.
// Ожидается requestType == INVALID, без обращения к сети.
TEST_F(OrderGatewayTest, RejectsBadMarkersDuringDeserialization) {
    for (const size_t offset : {size_t{0}, size_t{35}}) {
        SCOPED_TRACE(offset);
        auto frame = encodeRequest(makeRequest(10, 1001));
        frame[offset] = 0;
        EXPECT_EQ(gateway_->deserializeClientRequest(frame).requestType,
                  clientRequestTypeEnum::INVALID);
    }
}

// Проверяет сериализатор. Вход: полностью заданный ответ каждого рабочего статуса.
// Ожидается точный 52-байтовый кадр, включая знаковую цену, сторону и остаток.
TEST_F(OrderGatewayTest, SerializesResponseWithExactWireLayout) {
    auto golden = nativeFrame(ResponseFrame{
        0xAA, 0x03,
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x08,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
        0xFF,
        0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x08,
        0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xFF
    }, {{2, 4}, {6, 4}, {10, 8}, {18, 8}, {27, 8}, {35, 8}, {43, 8}});

    clientResponseTypeDef response{
        clientResponseTypeEnum::FILLED, 0x44332211, 0x08776655,
        0x0807060504030201ULL, 0x1817161514131211ULL, side::SELL,
        -2, 0x0870605040302010ULL, 7
    };

    for (auto status : {clientResponseTypeEnum::ACCEPTED,
                        clientResponseTypeEnum::CANCELED,
                        clientResponseTypeEnum::FILLED,
                        clientResponseTypeEnum::CANCEL_REJECTED,
                        clientResponseTypeEnum::REJECTED}) {
        SCOPED_TRACE(static_cast<int>(status));
        response.responseStatus = status;
        golden[1] = static_cast<uint8_t>(status);
        EXPECT_EQ(gateway_->serializeClientResponse(response), golden);
    }
}

// Проверяет полный путь приёма. Вход: одна NEW-заявка через TCP.
// Ожидается ровно одна структура с теми же полями в очереди движка.
TEST_F(OrderGatewayTest, ReceivesCompleteRequest) {
    startGateway();
    const int client = connectClient();
    const auto expected = makeRequest(10, 1001);
    sendBytes(client, encodeRequest(expected));

    const auto received = takeRequests(1);
    ASSERT_EQ(received.size(), 1);
    expectRequest(received[0], expected);
    EXPECT_TRUE(noRequestsFor());
}

// Проверяет накопление фрагментов. Вход: сначала 10 байт, затем оставшиеся 26.
// Ожидается пустая очередь до полного кадра и одна правильная заявка после него.
TEST_F(OrderGatewayTest, PreservesFragmentedRequestUntilComplete) {
    startGateway();
    const int client = connectClient();
    const auto expected = makeRequest(10, 1001);
    const auto frame = encodeRequest(expected);

    sendBytes(client, std::span<const uint8_t>(frame).first(10));
    ASSERT_TRUE(noRequestsFor());
    sendBytes(client, std::span<const uint8_t>(frame).subspan(10));

    const auto received = takeRequests(1);
    ASSERT_EQ(received.size(), 1);
    expectRequest(received[0], expected);
    EXPECT_TRUE(noRequestsFor());
}

// Проверяет границы и порядок кадров. Вход: NEW, CANCEL и первые 10 байт NEW,
// затем хвост последней заявки. Ожидаются два запроса, затем ровно третий.
TEST_F(OrderGatewayTest, ReceivesConsecutiveRequestsAndPreservesIncompleteTail) {
    startGateway();
    const int client = connectClient();
    const auto first = makeRequest(10, 1001);
    auto second = makeRequest(10, 9001);
    second.requestType = clientRequestTypeEnum::CANCEL;
    second.sideValue = side::INVALID;
    const auto third = makeRequest(10, 1003);

    const auto firstFrame = encodeRequest(first);
    const auto secondFrame = encodeRequest(second);
    const auto thirdFrame = encodeRequest(third);
    std::vector<uint8_t> bytes(firstFrame.begin(), firstFrame.end());
    bytes.insert(bytes.end(), secondFrame.begin(), secondFrame.end());
    bytes.insert(bytes.end(), thirdFrame.begin(), thirdFrame.begin() + 10);
    sendBytes(client, bytes);

    const auto initial = takeRequests(2);
    ASSERT_EQ(initial.size(), 2);
    expectRequest(initial[0], first);
    expectRequest(initial[1], second);
    ASSERT_TRUE(noRequestsFor());

    sendBytes(client, std::span<const uint8_t>(thirdFrame).subspan(10));
    const auto remaining = takeRequests(1);
    ASSERT_EQ(remaining.size(), 1);
    expectRequest(remaining[0], third);
    EXPECT_TRUE(noRequestsFor());
}

// Проверяет независимость отправки от входящего трафика. Вход: заявка, затем
// два ответа в очереди. Клиент ничего больше не пишет и получает оба кадра по порядку.
TEST_F(OrderGatewayTest, SendsResponsesWithoutMoreClientTraffic) {
    startGateway();
    const int client = connectClient();
    const auto request = makeRequest(10, 1001);
    sendBytes(client, encodeRequest(request));
    ASSERT_EQ(takeRequests(1).size(), 1);
    ASSERT_TRUE(noRequestsFor());

    auto accepted = makeResponse(request);
    auto filled = accepted;
    filled.responseStatus = clientResponseTypeEnum::FILLED;
    filled.qty = request.qty;
    filled.leavesQty = 0;
    publishResponse(accepted);
    publishResponse(filled);

    expectResponse(client, accepted);
    expectResponse(client, filled);
    EXPECT_FALSE(waitForSocket(client, POLLIN, Clock::now() + QUIET_INTERVAL));
}

// Проверяет маршрутизацию. Вход: два разных clientId и перемешанные ответы.
// Ожидается доставка только своему клиенту с сохранением его порядка сообщений.
TEST_F(OrderGatewayTest, RoutesResponsesAndPreservesOrderForEachClient) {
    startGateway();
    const int firstClient = connectClient();
    const int secondClient = connectClient();
    const auto first = makeRequest(10, 1001);
    const auto second = makeRequest(20, 2001);
    sendBytes(firstClient, encodeRequest(first));
    sendBytes(secondClient, encodeRequest(second));

    const auto received = takeRequests(2);
    ASSERT_EQ(received.size(), 2);
    for (const auto& expected : {first, second}) {
        const auto it = std::find_if(received.begin(), received.end(), [&](const auto& request) {
            return request.clientId == expected.clientId;
        });
        ASSERT_NE(it, received.end());
        expectRequest(*it, expected);
    }

    auto firstAccepted = makeResponse(first);
    auto secondAccepted = makeResponse(second);
    auto firstFilled = firstAccepted;
    auto secondFilled = secondAccepted;
    firstFilled.responseStatus = secondFilled.responseStatus = clientResponseTypeEnum::FILLED;
    firstFilled.qty = secondFilled.qty = 2;
    firstFilled.leavesQty = secondFilled.leavesQty = 5;

    publishResponse(secondAccepted);
    publishResponse(firstAccepted);
    publishResponse(secondFilled);
    publishResponse(firstFilled);

    expectResponse(firstClient, firstAccepted);
    expectResponse(firstClient, firstFilled);
    expectResponse(secondClient, secondAccepted);
    expectResponse(secondClient, secondFilled);
    EXPECT_FALSE(waitForSocket(firstClient, POLLIN, Clock::now() + QUIET_INTERVAL));
    EXPECT_FALSE(waitForSocket(secondClient, POLLIN, Clock::now() + QUIET_INTERVAL));
}

// Проверяет half-close. Вход: полный запрос и shutdown(SHUT_WR) от клиента.
// Ожидается передача запроса движку и возможность получить последующий ответ.
TEST_F(OrderGatewayTest, CanReplyAfterClientShutsDownWriting) {
    startGateway();
    const int client = connectClient();
    const auto request = makeRequest(10, 1001);
    sendBytes(client, encodeRequest(request));
    ASSERT_EQ(shutdown(client, SHUT_WR), 0);
    const auto received = takeRequests(1);
    ASSERT_EQ(received.size(), 1);
    expectRequest(received[0], request);
    ASSERT_TRUE(noRequestsFor());

    const auto response = makeResponse(request);
    publishResponse(response);
    expectResponse(client, response);
}

// Проверяет EOF внутри кадра. Вход: 10 байт запроса и завершение отправки.
// Ожидается закрытие соединения без передачи неполной заявки движку.
TEST_F(OrderGatewayTest, RejectsIncompleteFrameAtEof) {
    startGateway();
    const int client = connectClient();
    const auto frame = encodeRequest(makeRequest(10, 1001));
    sendBytes(client, std::span<const uint8_t>(frame).first(10));
    ASSERT_EQ(shutdown(client, SHUT_WR), 0);

    EXPECT_TRUE(waitForPeerClose(client));
    EXPECT_EQ(requests_.getNextSlotToRead(), nullptr);
}

// Проверяет очистку и перезапуск. Вход: активный клиент, stop и новая инициализация.
// Ожидаются закрытые fd/соединение и работа нового подключения с прежним clientId.
TEST_F(OrderGatewayTest, StopClosesSocketsAndCanRestart) {
    startGateway();
    const int client = connectClient();
    const auto request = makeRequest(10, 1001);
    sendBytes(client, encodeRequest(request));
    ASSERT_EQ(takeRequests(1).size(), 1);
    ASSERT_FALSE(gateway_->startOrderGatewayThread());

    ASSERT_TRUE(gateway_->stopOrderGatewayThread());
    EXPECT_EQ(fcntl(listenerFd_, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
    EXPECT_EQ(fcntl(epollFd_, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
    EXPECT_TRUE(waitForPeerClose(client));
    ASSERT_TRUE(gateway_->stopOrderGatewayThread());

    // Проверяем освобождение исходного порта до запуска на новом порту ОС.
    const int reboundFd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_GE(reboundFd, 0);
    {
        SocketHandle rebound(reboundFd);
        const int one = 1;
        ASSERT_EQ(setsockopt(reboundFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)), 0);
        EXPECT_EQ(bind(reboundFd, reinterpret_cast<const sockaddr*>(&serverAddress_),
                       sizeof(serverAddress_)), 0);
    }

    startGateway();
    const int nextClient = connectClient();
    const auto nextRequest = makeRequest(10, 1002);
    sendBytes(nextClient, encodeRequest(nextRequest));
    const auto received = takeRequests(1);
    ASSERT_EQ(received.size(), 1);
    expectRequest(received[0], nextRequest);
    const auto response = makeResponse(nextRequest);
    publishResponse(response);
    expectResponse(nextClient, response);
}

// Проверяет деструктор без явного stop. Вход: работающий gateway с клиентом.
// Ожидаются завершение потока, закрытие listener/epoll и отключение клиента.
TEST_F(OrderGatewayTest, DestructorStopsGatewayAndClosesSockets) {
    startGateway();
    const int client = connectClient();
    sendBytes(client, encodeRequest(makeRequest(10, 1001)));
    ASSERT_EQ(takeRequests(1).size(), 1);

    gateway_.reset();
    EXPECT_EQ(fcntl(listenerFd_, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
    EXPECT_EQ(fcntl(epollFd_, F_GETFD), -1);
    EXPECT_EQ(errno, EBADF);
    EXPECT_TRUE(waitForPeerClose(client));
}

enum class InvalidFrame { START_MARKER, END_MARKER, REQUEST_TYPE, CLIENT_ID };

class InvalidOrderGatewayRequestTest
    : public OrderGatewayTest,
      public ::testing::WithParamInterface<InvalidFrame> {};

// Проверяет отказ и изоляцию клиентов. Вход: повреждённый кадр от второго клиента.
// Ожидается отключение только второго клиента; первый продолжает получать ответы.
TEST_P(InvalidOrderGatewayRequestTest, DisconnectsBadClientAndKeepsGatewayRunning) {
    startGateway();
    const int healthyClient = connectClient();
    sendBytes(healthyClient, encodeRequest(makeRequest(10, 1001)));
    ASSERT_EQ(takeRequests(1).size(), 1);

    const int badClient = connectClient();
    auto frame = encodeRequest(makeRequest(20, 2001));
    switch (GetParam()) {
        case InvalidFrame::START_MARKER: frame[0] = 0; break;
        case InvalidFrame::END_MARKER: frame[35] = 0; break;
        case InvalidFrame::REQUEST_TYPE: frame[1] = 0x7F; break;
        case InvalidFrame::CLIENT_ID: putField(frame, 2, CLIENT_ID_INVALID); break;
    }
    sendBytes(badClient, frame);
    ASSERT_TRUE(waitForPeerClose(badClient));
    ASSERT_EQ(requests_.getNextSlotToRead(), nullptr);

    const auto nextRequest = makeRequest(10, 1002);
    sendBytes(healthyClient, encodeRequest(nextRequest));
    const auto received = takeRequests(1);
    ASSERT_EQ(received.size(), 1);
    expectRequest(received[0], nextRequest);
    const auto response = makeResponse(nextRequest);
    publishResponse(response);
    expectResponse(healthyClient, response);
}

INSTANTIATE_TEST_SUITE_P(
    MalformedFrames, InvalidOrderGatewayRequestTest,
    ::testing::Values(InvalidFrame::START_MARKER, InvalidFrame::END_MARKER,
                      InvalidFrame::REQUEST_TYPE, InvalidFrame::CLIENT_ID),
    [](const ::testing::TestParamInfo<InvalidFrame>& info) {
        switch (info.param) {
            case InvalidFrame::START_MARKER: return std::string("StartMarker");
            case InvalidFrame::END_MARKER: return std::string("EndMarker");
            case InvalidFrame::REQUEST_TYPE: return std::string("RequestType");
            case InvalidFrame::CLIENT_ID: return std::string("ClientId");
        }
        return std::string("Unknown");
    });

} // namespace
