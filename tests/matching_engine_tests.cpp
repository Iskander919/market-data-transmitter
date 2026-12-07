#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "matching_engine.h"

namespace {

using namespace exchange;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr auto RESPONSE_TIMEOUT = 2s;
constexpr auto IDLE_INTERVAL = 50ms;
constexpr size_t BATCH_SIZE = 16;

template <typename Queue>
using QueueValue = std::remove_cv_t<
    std::remove_reference_t<decltype(*std::declval<Queue&>().getNextSlotToRead())>>;

template <typename Queue>
std::vector<QueueValue<Queue>> takeMessages(Queue& queue, size_t count) {
    std::vector<QueueValue<Queue>> result;
    const auto deadline = Clock::now() + RESPONSE_TIMEOUT;

    while (result.size() < count && Clock::now() < deadline) {
        if (auto* message = queue.getNextSlotToRead()) {
            result.push_back(*message);
            queue.updateReadIndex();
        } else {
            std::this_thread::sleep_for(1ms);
        }
    }
    return result;
}

// Применяется после join(): производитель уже не может добавить новые сообщения.
template <typename Queue>
std::vector<QueueValue<Queue>> drainMessages(Queue& queue) {
    std::vector<QueueValue<Queue>> result;
    while (auto* message = queue.getNextSlotToRead()) {
        result.push_back(*message);
        queue.updateReadIndex();
    }
    return result;
}

clientRequestTypeDef newRequest(client_id clientId, order_id clientOrderId,
                               ticker_id tickerId = 0, side orderSide = side::BUY,
                               price orderPrice = 100, quantity qty = 5) {
    clientRequestTypeDef request{};
    request.requestType = clientRequestTypeEnum::NEW;
    request.clientId = clientId;
    request.tickerId = tickerId;
    request.orderId = clientOrderId;
    request.sideValue = orderSide;
    request.priceValue = orderPrice;
    request.qty = qty;
    return request;
}

clientRequestTypeDef cancelRequest(client_id clientId, ticker_id tickerId,
                                  order_id marketOrderId) {
    clientRequestTypeDef request{};
    request.requestType = clientRequestTypeEnum::CANCEL;
    request.clientId = clientId;
    request.tickerId = tickerId;
    // В CANCEL передаётся биржевой ID из ACCEPTED, а не клиентский ID NEW.
    request.orderId = marketOrderId;
    return request;
}

void expectAccepted(const clientResponseTypeDef& response,
                    const clientRequestTypeDef& request) {
    EXPECT_EQ(response.responseStatus, clientResponseTypeEnum::ACCEPTED);
    EXPECT_EQ(response.clientId, request.clientId);
    EXPECT_EQ(response.tickerId, request.tickerId);
    EXPECT_EQ(response.clientOrderId, request.orderId);
    EXPECT_NE(response.marketOrderId, ORDER_ID_INVALID);
    EXPECT_EQ(response.sideValue, request.sideValue);
    EXPECT_EQ(response.priceValue, request.priceValue);
    EXPECT_EQ(response.qty, 0);
    EXPECT_EQ(response.leavesQty, request.qty);
}

void expectAdd(const marketDataTypeDef& update,
               const clientRequestTypeDef& request, order_id marketOrderId) {
    EXPECT_EQ(update.marketUpdateType, MarketUpdateType::ADD);
    EXPECT_EQ(update.orderId, marketOrderId);
    EXPECT_EQ(update.tickerId, request.tickerId);
    EXPECT_EQ(update.sideValue, request.sideValue);
    EXPECT_EQ(update.priceValue, request.priceValue);
    EXPECT_EQ(update.quant, request.qty);
    EXPECT_NE(update.priorityValue, PRIORITY_INVALID);
}

void expectFill(const clientResponseTypeDef& response,
                const clientRequestTypeDef& request, order_id marketOrderId,
                price executionPrice, quantity fillQty, quantity leavesQty) {
    EXPECT_EQ(response.responseStatus, clientResponseTypeEnum::FILLED);
    EXPECT_EQ(response.clientId, request.clientId);
    EXPECT_EQ(response.tickerId, request.tickerId);
    EXPECT_EQ(response.clientOrderId, request.orderId);
    EXPECT_EQ(response.marketOrderId, marketOrderId);
    EXPECT_EQ(response.sideValue, request.sideValue);
    EXPECT_EQ(response.priceValue, executionPrice);
    EXPECT_EQ(response.qty, fillQty);
    EXPECT_EQ(response.leavesQty, leavesQty);
}

class MatchingEngineTest : public ::testing::Test {
protected:
    // В тесте один производитель запросов и один потребитель каждой выходной
    // очереди. Запас ёмкости покрывает весь пакет, включая ответы обеим сторонам.
    ClientReqLFQueue requests_{256};
    ClientResponseLFQueue responses_{256};
    MarketUpdateLFQueue updates_{256};
    Logger logger_{"/dev/null"};
    std::unique_ptr<MatchingEngine> engine_;

    void SetUp() override {
        engine_ = std::make_unique<MatchingEngine>(
            &updates_, &requests_, &responses_, &logger_);
    }

    void TearDown() override {
        // Очереди и logger живут дольше движка, в том числе при падении assertion.
        engine_.reset();
    }

    void submit(const clientRequestTypeDef& request) {
        *requests_.getNextSlotToWrite() = request;
        requests_.updateWriteIndex();
    }

    auto responses(size_t count) { return takeMessages(responses_, count); }
    auto updates(size_t count) { return takeMessages(updates_, count); }

    bool noOutputsWhileIdle() {
        const auto deadline = Clock::now() + IDLE_INTERVAL;
        do {
            if (responses_.getNextSlotToRead() != nullptr ||
                updates_.getNextSlotToRead() != nullptr) {
                return false;
            }
            std::this_thread::sleep_for(1ms);
        } while (Clock::now() < deadline);
        return responses_.getNextSlotToRead() == nullptr &&
               updates_.getNextSlotToRead() == nullptr;
    }

    // Вызывается после stop()/уничтожения, чтобы проверить отсутствие дублей.
    void expectQueuesEmpty() {
        EXPECT_EQ(requests_.getNextSlotToRead(), nullptr);
        EXPECT_EQ(responses_.getNextSlotToRead(), nullptr);
        EXPECT_EQ(updates_.getNextSlotToRead(), nullptr);
    }

    std::vector<clientRequestTypeDef> submitBatch() {
        std::vector<clientRequestTypeDef> batch;
        for (size_t i = 0; i < BATCH_SIZE; ++i) {
            // Все заявки BUY по одной цене: ни сделок, ни коллизий цен.
            batch.push_back(newRequest(
                static_cast<client_id>(10 + i % 3), 1001 + i * 3,
                static_cast<ticker_id>(i % ME_MAX_TICKERS), side::BUY,
                100, static_cast<quantity>(i + 1)));
            submit(batch.back());
        }
        return batch;
    }

    void expectBatch(const std::vector<clientRequestTypeDef>& batch,
                     const std::vector<clientResponseTypeDef>& clientResponses,
                     const std::vector<marketDataTypeDef>& marketUpdates) {
        ASSERT_EQ(clientResponses.size(), batch.size());
        ASSERT_EQ(marketUpdates.size(), batch.size());
        for (size_t i = 0; i < batch.size(); ++i) {
            SCOPED_TRACE(i);
            expectAccepted(clientResponses[i], batch[i]);
            expectAdd(marketUpdates[i], batch[i], clientResponses[i].marketOrderId);
        }
    }
};

// Проверяет ожидание пустой очереди. Вход: запуск без заявок, затем NEW.
// Ожидается отсутствие лишних сообщений и обработка заявки после простоя.
TEST_F(MatchingEngineTest, ProcessesRequestAfterIdleStart) {
    engine_->start();
    ASSERT_TRUE(noOutputsWhileIdle());

    const auto request = newRequest(10, 1001);
    submit(request);
    const auto clientResponses = responses(1);
    const auto marketUpdates = updates(1);
    engine_->stop();

    ASSERT_EQ(clientResponses.size(), 1);
    ASSERT_EQ(marketUpdates.size(), 1);
    expectAccepted(clientResponses[0], request);
    expectAdd(marketUpdates[0], request, clientResponses[0].marketOrderId);
    expectQueuesEmpty();
}

// Проверяет путь одной заявки и верхнюю допустимую границу tickerId.
// Вход: NEW для последнего тикера. Ожидаются ACCEPTED и ADD со всеми нужными полями.
TEST_F(MatchingEngineTest, ProcessesSingleRequestForLastValidTicker) {
    const auto request = newRequest(42, 12345,
        static_cast<ticker_id>(ME_MAX_TICKERS - 1), side::SELL, 105, 7);
    submit(request);
    engine_->start();
    const auto clientResponses = responses(1);
    const auto marketUpdates = updates(1);
    engine_->stop();

    ASSERT_EQ(clientResponses.size(), 1);
    ASSERT_EQ(marketUpdates.size(), 1);
    expectAccepted(clientResponses[0], request);
    expectAdd(marketUpdates[0], request, clientResponses[0].marketOrderId);
    expectQueuesEmpty();
}

// Проверяет порядок и однократность обработки пакета через run(). Вход: 16 NEW.
// Ожидается по одному ACCEPTED/ADD на заявку в порядке входной очереди.
TEST_F(MatchingEngineTest, ProcessesBatchInOrderWithoutDuplicates) {
    const auto batch = submitBatch();
    engine_->start();
    const auto clientResponses = responses(batch.size());
    const auto marketUpdates = updates(batch.size());
    engine_->stop();

    expectBatch(batch, clientResponses, marketUpdates);
    expectQueuesEmpty();
}

// Проверяет связку движок/книга. Вход: SELL, затем пересекающий BUY другого клиента.
// Ожидаются исполнения обеим сторонам по цене SELL, TRADE и удаление пассивного ордера.
TEST_F(MatchingEngineTest, MatchesOrdersAndPublishesBothClientFills) {
    engine_->start();
    const auto passive = newRequest(10, 1001, 0, side::SELL, 100, 5);
    submit(passive);
    const auto initialResponses = responses(1);
    const auto initialUpdates = updates(1);
    ASSERT_EQ(initialResponses.size(), 1);
    ASSERT_EQ(initialUpdates.size(), 1);
    expectAccepted(initialResponses[0], passive);
    expectAdd(initialUpdates[0], passive, initialResponses[0].marketOrderId);

    const auto aggressive = newRequest(20, 2001, 0, side::BUY, 105, 5);
    submit(aggressive);
    const auto fills = responses(3);
    const auto tradeUpdates = updates(2);
    engine_->stop();

    ASSERT_EQ(fills.size(), 3);
    ASSERT_EQ(tradeUpdates.size(), 2);
    expectAccepted(fills[0], aggressive);
    expectFill(fills[1], aggressive, fills[0].marketOrderId, 100, 5, 0);
    expectFill(fills[2], passive, initialResponses[0].marketOrderId, 100, 5, 0);
    EXPECT_EQ(tradeUpdates[0].marketUpdateType, MarketUpdateType::TRADE);
    EXPECT_EQ(tradeUpdates[0].tickerId, 0);
    EXPECT_EQ(tradeUpdates[0].priceValue, 100);
    EXPECT_EQ(tradeUpdates[0].quant, 5);
    EXPECT_EQ(tradeUpdates[1].marketUpdateType, MarketUpdateType::CANCEL);
    EXPECT_EQ(tradeUpdates[1].orderId, initialResponses[0].marketOrderId);
    EXPECT_EQ(tradeUpdates[1].tickerId, 0);
    expectQueuesEmpty();
}

// Проверяет изоляцию книг. Вход: пересекающиеся цены разных тикеров, затем BUY
// нужного тикера. Ожидается отсутствие первой сделки и исполнение только в книге 0.
TEST_F(MatchingEngineTest, KeepsOrdersForDifferentTickersSeparate) {
    engine_->start();
    const auto first = newRequest(10, 1001, 0, side::SELL, 100, 5);
    const auto second = newRequest(20, 2001, 1, side::BUY, 105, 5);
    submit(first);
    submit(second);
    const auto initialResponses = responses(2);
    const auto initialUpdates = updates(2);
    ASSERT_EQ(initialResponses.size(), 2);
    ASSERT_EQ(initialUpdates.size(), 2);
    expectAccepted(initialResponses[0], first);
    expectAccepted(initialResponses[1], second);
    expectAdd(initialUpdates[0], first, initialResponses[0].marketOrderId);
    expectAdd(initialUpdates[1], second, initialResponses[1].marketOrderId);

    const auto matching = newRequest(30, 3001, 0, side::BUY, 105, 5);
    submit(matching);
    const auto fills = responses(3);
    const auto tradeUpdates = updates(2);
    engine_->stop();

    ASSERT_EQ(fills.size(), 3);
    ASSERT_EQ(tradeUpdates.size(), 2);
    expectAccepted(fills[0], matching);
    expectFill(fills[1], matching, fills[0].marketOrderId, 100, 5, 0);
    expectFill(fills[2], first, initialResponses[0].marketOrderId, 100, 5, 0);
    for (const auto& update : tradeUpdates) {
        EXPECT_EQ(update.tickerId, 0);
    }
    expectQueuesEmpty();
}

// Проверяет отмену через входную очередь. Вход: NEW, CANCEL по биржевому ID,
// повторный CANCEL и встречный NEW. Ожидаются отмена, отказ и постановка нового ордера.
TEST_F(MatchingEngineTest, CancelsOrderThroughRequestQueue) {
    engine_->start();
    const auto original = newRequest(10, 1001, 0, side::SELL, 100, 5);
    submit(original);
    const auto accepted = responses(1);
    ASSERT_EQ(accepted.size(), 1);
    ASSERT_EQ(updates(1).size(), 1);
    const auto cancel = cancelRequest(10, 0, accepted[0].marketOrderId);

    submit(cancel);
    const auto canceled = responses(1);
    const auto cancelUpdates = updates(1);
    ASSERT_EQ(canceled.size(), 1);
    ASSERT_EQ(cancelUpdates.size(), 1);
    EXPECT_EQ(canceled[0].responseStatus, clientResponseTypeEnum::CANCELED);
    EXPECT_EQ(canceled[0].clientId, original.clientId);
    EXPECT_EQ(canceled[0].tickerId, original.tickerId);
    EXPECT_EQ(canceled[0].clientOrderId, original.orderId);
    EXPECT_EQ(canceled[0].marketOrderId, accepted[0].marketOrderId);
    EXPECT_EQ(cancelUpdates[0].marketUpdateType, MarketUpdateType::CANCEL);
    EXPECT_EQ(cancelUpdates[0].orderId, accepted[0].marketOrderId);

    submit(cancel);
    const auto rejected = responses(1);
    ASSERT_EQ(rejected.size(), 1);
    EXPECT_EQ(rejected[0].responseStatus, clientResponseTypeEnum::CANCEL_REJECTED);
    EXPECT_EQ(rejected[0].clientId, original.clientId);

    const auto next = newRequest(20, 2001, 0, side::BUY, 100, 5);
    submit(next);
    const auto nextResponses = responses(1);
    const auto nextUpdates = updates(1);
    engine_->stop();
    ASSERT_EQ(nextResponses.size(), 1);
    ASSERT_EQ(nextUpdates.size(), 1);
    expectAccepted(nextResponses[0], next);
    expectAdd(nextUpdates[0], next, nextResponses[0].marketOrderId);
    expectQueuesEmpty();
}

// Проверяет маршрутизацию CANCEL по тикеру. Вход: SELL в двух книгах одного клиента,
// отмена в книге 0, затем BUY в обеих книгах. Ожидается сделка только в книге 1.
TEST_F(MatchingEngineTest, CancelsOnlyInRequestedTickerBook) {
    engine_->start();
    const auto first = newRequest(10, 1001, 0, side::SELL, 100, 5);
    const auto second = newRequest(10, 1002, 1, side::SELL, 100, 5);
    submit(first);
    submit(second);
    const auto accepted = responses(2);
    ASSERT_EQ(accepted.size(), 2);
    ASSERT_EQ(updates(2).size(), 2);

    submit(cancelRequest(10, 0, accepted[0].marketOrderId));
    const auto canceled = responses(1);
    const auto cancelUpdates = updates(1);
    ASSERT_EQ(canceled.size(), 1);
    ASSERT_EQ(cancelUpdates.size(), 1);
    EXPECT_EQ(canceled[0].responseStatus, clientResponseTypeEnum::CANCELED);
    EXPECT_EQ(canceled[0].tickerId, 0);
    EXPECT_EQ(canceled[0].clientOrderId, first.orderId);
    EXPECT_EQ(cancelUpdates[0].marketUpdateType, MarketUpdateType::CANCEL);
    EXPECT_EQ(cancelUpdates[0].tickerId, 0);

    const auto matching = newRequest(20, 2001, 1, side::BUY, 100, 5);
    submit(matching);
    const auto fills = responses(3);
    const auto tradeUpdates = updates(2);
    ASSERT_EQ(fills.size(), 3);
    ASSERT_EQ(tradeUpdates.size(), 2);
    expectFill(fills[1], matching, fills[0].marketOrderId, 100, 5, 0);
    expectFill(fills[2], second, accepted[1].marketOrderId, 100, 5, 0);
    for (const auto& update : tradeUpdates) {
        EXPECT_EQ(update.tickerId, 1);
    }

    const auto nonMatching = newRequest(30, 3001, 0, side::BUY, 100, 5);
    submit(nonMatching);
    const auto finalResponses = responses(1);
    const auto finalUpdates = updates(1);
    engine_->stop();
    ASSERT_EQ(finalResponses.size(), 1);
    ASSERT_EQ(finalUpdates.size(), 1);
    expectAccepted(finalResponses[0], nonMatching);
    expectAdd(finalUpdates[0], nonMatching, finalResponses[0].marketOrderId);
    expectQueuesEmpty();
}

// Проверяет дренирование при stop(). Вход: пакет заявок до запуска и немедленный stop.
// Ожидается обработка всего пакета до возврата из stop(), без новых записей продюсера.
TEST_F(MatchingEngineTest, StopProcessesAllPreviouslyQueuedRequests) {
    const auto batch = submitBatch();
    engine_->start();
    engine_->stop();

    const auto clientResponses = drainMessages(responses_);
    const auto marketUpdates = drainMessages(updates_);
    expectBatch(batch, clientResponses, marketUpdates);
    expectQueuesEmpty();
}

// Проверяет остановку пустого движка. Вход: запуск без заявок и два вызова stop().
// Ожидается завершение потока без зависания, исключений и выходных сообщений.
TEST_F(MatchingEngineTest, StopsIdleEngineAndAllowsRepeatedStop) {
    engine_->start();
    ASSERT_TRUE(noOutputsWhileIdle());
    engine_->stop();
    engine_->stop();
    expectQueuesEmpty();
}

// Проверяет перезапуск потока с сохранением книг. Вход: NEW, stop/start и CANCEL.
// Ожидается успешная отмена ордера, созданного до остановки потока.
TEST_F(MatchingEngineTest, RestartPreservesExistingOrders) {
    engine_->start();
    const auto original = newRequest(10, 1001, 0, side::SELL, 100, 5);
    submit(original);
    const auto accepted = responses(1);
    ASSERT_EQ(accepted.size(), 1);
    ASSERT_EQ(updates(1).size(), 1);
    engine_->stop();

    engine_->start();
    submit(cancelRequest(10, 0, accepted[0].marketOrderId));
    const auto canceled = responses(1);
    const auto cancelUpdates = updates(1);
    engine_->stop();

    ASSERT_EQ(canceled.size(), 1);
    ASSERT_EQ(cancelUpdates.size(), 1);
    EXPECT_EQ(canceled[0].responseStatus, clientResponseTypeEnum::CANCELED);
    EXPECT_EQ(canceled[0].marketOrderId, accepted[0].marketOrderId);
    EXPECT_EQ(canceled[0].clientOrderId, original.orderId);
    EXPECT_EQ(canceled[0].clientId, original.clientId);
    EXPECT_EQ(cancelUpdates[0].marketUpdateType, MarketUpdateType::CANCEL);
    EXPECT_EQ(cancelUpdates[0].orderId, accepted[0].marketOrderId);
    expectQueuesEmpty();
}

// Проверяет завершение в деструкторе. Вход: заранее заполненная очередь и start()
// без явного stop(). После уничтожения движка все ответы и обновления доступны.
TEST_F(MatchingEngineTest, DestructorProcessesQueuedRequestsAndJoinsThread) {
    const auto batch = submitBatch();
    engine_->start();
    engine_.reset();

    const auto clientResponses = drainMessages(responses_);
    const auto marketUpdates = drainMessages(updates_);
    expectBatch(batch, clientResponses, marketUpdates);
    expectQueuesEmpty();
}

struct InvalidTickerCase {
    clientRequestTypeEnum type;
    ticker_id ticker;
    const char* name;
};

class InvalidMatchingEngineTickerTest
    : public MatchingEngineTest,
      public ::testing::WithParamInterface<InvalidTickerCase> {};

// Проверяет отказ и продолжение работы. Вход: NEW/CANCEL с недопустимым tickerId,
// затем корректный NEW. Ожидаются нужный отказ, ACCEPTED и только один ADD.
TEST_P(InvalidMatchingEngineTickerTest, RejectsTickerAndContinuesProcessing) {
    const auto testCase = GetParam();
    auto invalid = newRequest(10, 1001, testCase.ticker);
    invalid.requestType = testCase.type;
    const auto valid = newRequest(20, 2001, 0, side::BUY, 100, 5);
    submit(invalid);
    submit(valid);
    engine_->start();
    const auto clientResponses = responses(2);
    const auto marketUpdates = updates(1);
    engine_->stop();

    ASSERT_EQ(clientResponses.size(), 2);
    ASSERT_EQ(marketUpdates.size(), 1);
    const auto expectedStatus = testCase.type == clientRequestTypeEnum::NEW
        ? clientResponseTypeEnum::REJECTED
        : clientResponseTypeEnum::CANCEL_REJECTED;
    EXPECT_EQ(clientResponses[0].responseStatus, expectedStatus);
    EXPECT_EQ(clientResponses[0].clientId, invalid.clientId);
    EXPECT_EQ(clientResponses[0].tickerId, invalid.tickerId);
    expectAccepted(clientResponses[1], valid);
    expectAdd(marketUpdates[0], valid, clientResponses[1].marketOrderId);
    expectQueuesEmpty();
}

INSTANTIATE_TEST_SUITE_P(
    InvalidTickers, InvalidMatchingEngineTickerTest,
    ::testing::Values(
        InvalidTickerCase{clientRequestTypeEnum::NEW,
                          static_cast<ticker_id>(ME_MAX_TICKERS), "NewAtLimit"},
        InvalidTickerCase{clientRequestTypeEnum::CANCEL,
                          static_cast<ticker_id>(ME_MAX_TICKERS), "CancelAtLimit"},
        InvalidTickerCase{clientRequestTypeEnum::NEW, TICKER_ID_INVALID, "NewInvalid"},
        InvalidTickerCase{clientRequestTypeEnum::CANCEL, TICKER_ID_INVALID, "CancelInvalid"}),
    [](const ::testing::TestParamInfo<InvalidTickerCase>& info) {
        return std::string(info.param.name);
    });

} // namespace
