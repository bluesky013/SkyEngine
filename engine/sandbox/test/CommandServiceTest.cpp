//
// Created on 2026/09/21.
//

#include <editor/core/command/CommandService.h>
#include <editor/core/command/UndoCommand.h>
#include <gtest/gtest.h>
#include <memory>
#include <utility>
#include <vector>

namespace sky::editor {
    namespace {

        class AddCommand : public UndoCommand {
        public:
            AddCommand(int &target, int delta) : UndoCommand("add"), target(target), delta(delta)
            {
            }

            void Do() override
            {
                target += delta;
            }
            void Undo() override
            {
                target -= delta;
            }

        private:
            int &target;
            int  delta;
        };

        class CallbackCommand : public UndoCommand {
        public:
            CallbackCommand(std::function<void()> action, std::function<void()> inverse)
                : UndoCommand("callback"), action(std::move(action)), inverse(std::move(inverse))
            {
            }
            void Do() override
            {
                action();
            }
            void Undo() override
            {
                inverse();
            }

        private:
            std::function<void()> action;
            std::function<void()> inverse;
        };

        class NotifyingAdd final : public AddCommand {
        public:
            NotifyingAdd(int &target, int delta, std::function<void()> notify, bool *allowed = nullptr)
                : AddCommand(target, delta), notify(std::move(notify)), allowed(allowed)
            {
            }
            bool TryDo() override
            {
                if (allowed && !*allowed)
                    return false;
                Do();
                pending = notify;
                return true;
            }
            bool TryUndo() override
            {
                if (allowed && !*allowed)
                    return false;
                Undo();
                pending = notify;
                return true;
            }
            std::function<void()> TakeCommittedNotification() override
            {
                return std::exchange(pending, {});
            }

        private:
            std::function<void()> notify, pending;
            bool                 *allowed;
        };

        class GuardedAdd final : public UndoCommand {
        public:
            explicit GuardedAdd(int &target, bool *ready = nullptr) : UndoCommand("guarded add"), target(target), ready(ready)
            {
            }
            ~GuardedAdd() override
            {
                if (destroyed)
                    *destroyed = true;
                if (clearedOnDestruction)
                    *clearedOnDestruction = TryCommitExecution();
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                return Apply(1);
            }
            bool TryUndo() override
            {
                return Apply(-1);
            }
            bool SupportsCommitCheck() const override
            {
                return true;
            }
            std::function<void()> TakeCommittedNotification() override
            {
                return std::exchange(pending, {});
            }

            std::function<void()> notify;
            bool                 *destroyed            = nullptr;
            bool                 *clearedOnDestruction = nullptr;
            bool                 *secondCheck          = nullptr;

        private:
            bool Apply(int delta)
            {
                if ((ready && !*ready) || !TryCommitExecution())
                    return false;
                if (secondCheck)
                    *secondCheck = TryCommitExecution();
                target += delta;
                pending = notify;
                return true;
            }
            int                  &target;
            bool                 *ready;
            std::function<void()> pending;
        };

    } // namespace

    TEST(CommandServiceTest, CommitCheckCancellationPreservesValueAndHistoryAcrossFreshTraversals)
    {
        CommandService service;
        int            value = 0, checks = 0, notifications = 0;
        const auto     reject = [&]() {
            ++checks;
            return false;
        };
        const auto accept = [&]() {
            ++checks;
            return true;
        };
        auto cancelled    = std::make_unique<GuardedAdd>(value);
        cancelled->notify = [&]() { ++notifications; };
        EXPECT_FALSE(service.Execute(std::move(cancelled), reject));
        EXPECT_EQ(value, 0);
        EXPECT_EQ(service.GetUndoCount(), 0U);
        EXPECT_EQ(notifications, 0);
        auto command    = std::make_unique<GuardedAdd>(value);
        command->notify = [&]() { ++notifications; };
        ASSERT_TRUE(service.Execute(std::move(command), accept));
        EXPECT_FALSE(service.Undo(reject));
        EXPECT_EQ(value, 1);
        EXPECT_EQ(service.GetUndoCount(), 1U);
        EXPECT_EQ(service.GetRedoCount(), 0U);
        EXPECT_EQ(notifications, 1);
        ASSERT_TRUE(service.Undo(accept));
        EXPECT_FALSE(service.Redo(reject));
        EXPECT_EQ(value, 0);
        EXPECT_EQ(service.GetUndoCount(), 0U);
        EXPECT_EQ(service.GetRedoCount(), 1U);
        EXPECT_EQ(notifications, 2);
        ASSERT_TRUE(service.Redo(accept));
        EXPECT_EQ(value, 1);
        EXPECT_EQ(checks, 6);
        EXPECT_EQ(notifications, 3);
        ASSERT_TRUE(service.Undo());
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(checks, 6);
        EXPECT_EQ(notifications, 5);
    }

    TEST(CommandServiceTest, CommitCheckIsConsumedOnceAndReleasedBeforeNotifications)
    {
        CommandService                       service;
        int                                  value = 0, checks = 0;
        bool                                 repeated = true;
        auto                                 owner    = std::make_shared<int>();
        std::weak_ptr<int>                   retained = owner;
        CommandService::BeforeCommitCallback check    = [owner, &checks]() {
            ++checks;
            return true;
        };
        owner.reset();
        auto command         = std::make_unique<GuardedAdd>(value);
        command->secondCheck = &repeated;
        command->notify      = [&]() { EXPECT_TRUE(retained.expired()); };
        service.AddChangeCallback([&]() { EXPECT_TRUE(retained.expired()); });
        ASSERT_TRUE(service.Execute(std::move(command), std::exchange(check, {})));
        EXPECT_FALSE(repeated);
        EXPECT_EQ(checks, 1);
        EXPECT_EQ(value, 1);
        ASSERT_TRUE(service.Undo());
        EXPECT_TRUE(repeated);
        EXPECT_EQ(checks, 1);
    }

    TEST(CommandServiceTest, PreparationFailureReleasesUnconsumedCommitCheck)
    {
        CommandService service;
        int            value = 0, checks = 0;
        bool           ready = false;
        EXPECT_FALSE(service.Execute(std::make_unique<GuardedAdd>(value, &ready), [&]() {
            ++checks;
            return true;
        }));
        EXPECT_EQ(checks, 0);
        EXPECT_EQ(value, 0);
        ready = true;
        ASSERT_TRUE(service.Execute(std::make_unique<GuardedAdd>(value, &ready)));
        ready                                         = false;
        auto                                 owner    = std::make_shared<int>();
        std::weak_ptr<int>                   retained = owner;
        CommandService::BeforeCommitCallback check    = [owner, &checks]() {
            ++checks;
            return true;
        };
        owner.reset();
        EXPECT_FALSE(service.Undo(std::exchange(check, {})));
        EXPECT_TRUE(retained.expired());
        EXPECT_EQ(checks, 0);
        EXPECT_EQ(service.GetUndoCount(), 1U);
        ready = true;
        ASSERT_TRUE(service.Undo());
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(value, 1);
        EXPECT_EQ(checks, 0);
    }

    TEST(CommandServiceTest, CommitCheckRejectsUnsupportedCommandsAndTransactionGroups)
    {
        CommandService service;
        int            value = 0, checks = 0;
        const auto     check = [&]() {
            ++checks;
            return true;
        };
        EXPECT_FALSE(service.Execute(std::make_unique<AddCommand>(value, 1), check));
        ASSERT_TRUE(service.Execute(std::make_unique<AddCommand>(value, 1)));
        EXPECT_FALSE(service.Undo(check));
        EXPECT_EQ(value, 1);
        ASSERT_TRUE(service.Undo());
        EXPECT_FALSE(service.Redo(check));
        ASSERT_TRUE(service.Redo());
        service.Clear();
        service.BeginTransaction("group");
        EXPECT_FALSE(service.Execute(std::make_unique<GuardedAdd>(value), check));
        EXPECT_FALSE(service.Undo(check));
        EXPECT_FALSE(service.Redo(check));
        ASSERT_TRUE(service.Execute(std::make_unique<GuardedAdd>(value)));
        ASSERT_TRUE(service.Execute(std::make_unique<GuardedAdd>(value)));
        service.EndTransaction();
        EXPECT_EQ(value, 3);
        EXPECT_FALSE(service.Undo(check));
        EXPECT_EQ(service.GetUndoCount(), 1U);
        ASSERT_TRUE(service.Undo());
        EXPECT_EQ(value, 1);
        EXPECT_FALSE(service.Redo(check));
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(value, 3);
        EXPECT_EQ(checks, 0);
    }

    TEST(CommandServiceTest, CommitCheckClearingHistoryDoesNotReinsertOrRetainExecutionState)
    {
        for (int variant = 0; variant < 6; ++variant) {
            SCOPED_TRACE(variant);
            const int      operation = variant % 3;
            const bool     accepted  = variant >= 3;
            CommandService service;
            int            value     = 0;
            bool           destroyed = false, cleared = false;
            auto           command        = std::make_unique<GuardedAdd>(value);
            command->destroyed            = &destroyed;
            command->clearedOnDestruction = &cleared;
            const auto check              = [&]() {
                service.Clear();
                return accepted;
            };
            if (operation == 0) {
                EXPECT_EQ(service.Execute(std::move(command), check), accepted);
            } else {
                ASSERT_TRUE(service.Execute(std::move(command)));
                if (operation == 1) {
                    EXPECT_EQ(service.Undo(check), accepted);
                } else {
                    ASSERT_TRUE(service.Undo());
                    EXPECT_EQ(service.Redo(check), accepted);
                }
            }
            EXPECT_EQ(value, accepted ? (operation == 1 ? 0 : 1) : (operation == 1 ? 1 : 0));
            EXPECT_TRUE(destroyed);
            EXPECT_TRUE(cleared);
            EXPECT_EQ(service.GetUndoCount(), 0U);
            EXPECT_EQ(service.GetRedoCount(), 0U);
        }
    }

    TEST(CommandServiceTest, CommitCheckIsClearedBeforeHistoryOrDomainNotificationDestroysCommand)
    {
        for (const bool historyNotification : {false, true}) {
            SCOPED_TRACE(historyNotification);
            CommandService service;
            int            value     = 0;
            bool           destroyed = false, cleared = false, replacing = true;
            auto           command        = std::make_unique<GuardedAdd>(value);
            command->destroyed            = &destroyed;
            command->clearedOnDestruction = &cleared;
            const auto close              = [&]() {
                if (replacing) {
                    replacing = false;
                    service.Clear();
                }
            };
            if (historyNotification)
                service.AddChangeCallback(close);
            else
                command->notify = close;
            ASSERT_TRUE(service.Execute(std::move(command), []() { return true; }));
            EXPECT_EQ(value, 1);
            EXPECT_TRUE(destroyed);
            EXPECT_TRUE(cleared);
            EXPECT_EQ(service.GetUndoCount(), 0U);
        }
    }

    TEST(CommandServiceTest, ExecuteUndoRedo)
    {
        CommandService service;
        int            value = 0;

        EXPECT_FALSE(service.CanUndo());
        EXPECT_FALSE(service.CanRedo());

        service.Execute(std::make_unique<AddCommand>(value, 5));
        EXPECT_EQ(value, 5);
        EXPECT_TRUE(service.CanUndo());
        EXPECT_EQ(service.GetUndoCount(), 1u);

        EXPECT_TRUE(service.Undo());
        EXPECT_EQ(value, 0);
        EXPECT_TRUE(service.CanRedo());

        EXPECT_TRUE(service.Redo());
        EXPECT_EQ(value, 5);
        EXPECT_FALSE(service.CanRedo());
    }

    TEST(CommandServiceTest, ExecuteClearsRedo)
    {
        CommandService service;
        int            value = 0;

        service.Execute(std::make_unique<AddCommand>(value, 1));
        service.Undo();
        EXPECT_TRUE(service.CanRedo());

        service.Execute(std::make_unique<AddCommand>(value, 2));
        EXPECT_FALSE(service.CanRedo());
        EXPECT_EQ(value, 2);
    }

    TEST(CommandServiceTest, CommittedNotificationSeesPublishedHistoryAndSkipsFailure)
    {
        CommandService service;
        int            value = 0, notifications = 0;
        bool           allowed = true;
        auto           notify  = [&]() {
            ++notifications;
            EXPECT_EQ(service.GetUndoCount(), value == 5 ? 1U : 0U);
            EXPECT_EQ(service.GetRedoCount(), value == 5 ? 0U : 1U);
        };
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 5, notify, &allowed)));
        EXPECT_EQ(notifications, 1);
        allowed = false;
        EXPECT_FALSE(service.Undo());
        EXPECT_EQ(notifications, 1);
        EXPECT_EQ(value, 5);
        allowed = true;
        ASSERT_TRUE(service.Undo());
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(notifications, 3);
    }

    TEST(CommandServiceTest, TransactionNotificationsWaitForAllValuesAndHistory)
    {
        CommandService service;
        int            value = 0, notifications = 0;
        auto           notify = [&]() {
            ++notifications;
            EXPECT_TRUE(value == 0 || value == 3);
            EXPECT_EQ(service.GetUndoCount(), value == 3 ? 1U : 0U);
            EXPECT_EQ(service.GetRedoCount(), value == 3 ? 0U : 1U);
        };
        service.BeginTransaction("notify batch");
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 1, notify)));
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 2, notify)));
        EXPECT_EQ(notifications, 0);
        service.EndTransaction();
        EXPECT_EQ(notifications, 2);
        ASSERT_TRUE(service.Undo());
        EXPECT_EQ(notifications, 4);
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(notifications, 6);
    }

    TEST(CommandServiceTest, HistoryReplacementDiscardsOldNotificationBeforeCommandDestruction)
    {
        CommandService service;
        int            value = 0, notifications = 0;
        bool           replace = true;
        service.AddChangeCallback([&]() {
            if (replace) {
                replace = false;
                service.Clear();
            }
        });
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 1, [&]() { ++notifications; })));
        EXPECT_EQ(value, 1);
        EXPECT_EQ(service.GetUndoCount(), 0U);
        EXPECT_EQ(notifications, 0);
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 2, [&]() {
            ++notifications;
            service.Clear();
        })));
        EXPECT_EQ(value, 3);
        EXPECT_EQ(service.GetUndoCount(), 0U);
        EXPECT_EQ(notifications, 1);
    }

    TEST(CommandServiceTest, CommittedCallbackRunsOncePerPublishedHistoryStepAndNeverForQueueAcceptance)
    {
        CommandService service;
        int            value = 0, committed = 0, domain = 0;
        bool           allowed = true;
        service.SetCommittedCallback([&]() {
            EXPECT_TRUE(service.CanUndo() || service.CanRedo());
            ++committed;
        });
        auto notify = [&]() { ++domain; };
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 1, notify, &allowed)));
        EXPECT_EQ(committed, 1);
        EXPECT_EQ(domain, 1);
        allowed = false;
        EXPECT_FALSE(service.Undo());
        EXPECT_EQ(committed, 1);
        EXPECT_EQ(domain, 1);
        allowed = true;
        ASSERT_TRUE(service.Undo());
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(committed, 3);
        service.Clear();
        EXPECT_EQ(committed, 3);
        service.BeginTransaction("one accepted step");
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 2, notify)));
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 3, notify)));
        EXPECT_EQ(committed, 3);
        service.EndTransaction();
        EXPECT_EQ(committed, 4);
        ASSERT_TRUE(service.Undo());
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(committed, 6);
        class DeferredAdd final : public AddCommand {
        public:
            explicit DeferredAdd(int &value) : AddCommand(value, 1)
            {
            }
            CommandExecutionMode GetExecutionMode() const override
            {
                return CommandExecutionMode::HOST_SAFE_TICK;
            }
        };
        UndoCommandPtr                     pending;
        CommandService::CompletionCallback completion;
        service.SetExecutionDispatcher([&](UndoCommandPtr command, CommandService::CompletionCallback completed) {
            pending    = std::move(command);
            completion = std::move(completed);
            return true;
        });
        EXPECT_EQ(service.RequestExecute(std::make_unique<DeferredAdd>(value)), CommandSubmission::QUEUED);
        EXPECT_EQ(committed, 6);
        pending.reset();
        if (completion)
            completion(CommandCompletion::CANCELLED);
        EXPECT_EQ(committed, 6);
        EXPECT_EQ(service.RequestExecute(std::make_unique<DeferredAdd>(value)), CommandSubmission::QUEUED);
        ASSERT_TRUE(service.Execute(std::move(pending)));
        EXPECT_EQ(committed, 7);
    }

    TEST(CommandServiceTest, DomainNotificationThatReplacesHistorySuppressesOldCommittedCallback)
    {
        CommandService service;
        int            value = 0, committed = 0;
        service.SetCommittedCallback([&]() { ++committed; });
        ASSERT_TRUE(service.Execute(std::make_unique<NotifyingAdd>(value, 1, [&]() { service.Clear(); })));
        EXPECT_EQ(value, 1);
        EXPECT_EQ(committed, 0);
        EXPECT_FALSE(service.CanUndo());
    }

    TEST(CommandServiceTest, TransactionGroupsAsOneStep)
    {
        CommandService service;
        int            value = 0;

        service.BeginTransaction("batch");
        service.Execute(std::make_unique<AddCommand>(value, 1));
        service.Execute(std::make_unique<AddCommand>(value, 2));
        service.Execute(std::make_unique<AddCommand>(value, 3));
        service.EndTransaction();

        EXPECT_EQ(value, 6);
        EXPECT_EQ(service.GetUndoCount(), 1u);

        EXPECT_TRUE(service.Undo());
        EXPECT_EQ(value, 0);

        EXPECT_TRUE(service.Redo());
        EXPECT_EQ(value, 6);
    }

    TEST(CommandServiceTest, EmptyTransactionIsNoop)
    {
        CommandService service;
        service.BeginTransaction();
        service.EndTransaction();

        EXPECT_FALSE(service.CanUndo());
        EXPECT_EQ(service.GetUndoCount(), 0u);
    }

    TEST(CommandServiceTest, ObserversNotified)
    {
        CommandService service;
        int            value    = 0;
        int            notified = 0;
        const auto     id       = service.AddChangeCallback([&]() { ++notified; });

        service.Execute(std::make_unique<AddCommand>(value, 1));
        EXPECT_EQ(notified, 1);
        service.Undo();
        EXPECT_EQ(notified, 2);
        service.Redo();
        EXPECT_EQ(notified, 3);

        service.RemoveChangeCallback(id);
        service.Undo();
        EXPECT_EQ(notified, 3);
    }

    TEST(CommandServiceTest, HistoryPreparationCancelsPreviewBeforeUndoAndRedo)
    {
        CommandService service;
        int            value = 0;
        service.Execute(std::make_unique<AddCommand>(value, 5));
        int        restore  = 5;
        int        calls    = 0;
        const auto observer = service.AddBeforeHistoryCallback([&]() {
            value = restore;
            ++calls;
        });

        value = 99; // Uncommitted preview over the committed value.
        ASSERT_TRUE(service.Undo());
        EXPECT_EQ(value, 0);
        EXPECT_EQ(calls, 1);
        restore = 0;
        value   = 77;
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(value, 5);
        EXPECT_EQ(calls, 2);
        service.RemoveBeforeHistoryCallback(observer);
        ASSERT_TRUE(service.Undo());
        EXPECT_EQ(calls, 2);
    }

    TEST(CommandServiceTest, EmptyHistoryStillPreparesAndRecursiveTraversalIsRejected)
    {
        CommandService service;
        int            calls = 0;
        service.AddBeforeHistoryCallback([&]() {
            ++calls;
            EXPECT_FALSE(service.Undo());
            EXPECT_FALSE(service.Redo());
        });
        EXPECT_FALSE(service.Undo());
        EXPECT_FALSE(service.Redo());
        EXPECT_EQ(calls, 2);
        int value = 0;
        service.Execute(std::make_unique<AddCommand>(value, 3));
        ASSERT_TRUE(service.Undo());
        EXPECT_EQ(value, 0);
        EXPECT_EQ(calls, 3);
    }

    TEST(CommandServiceTest, HistoryPreparationSafelyRemovesAndAddsObservers)
    {
        CommandService             service;
        std::vector<int>           order;
        CommandService::CallbackId second = 0;
        CommandService::CallbackId late   = 0;
        const auto                 first  = service.AddBeforeHistoryCallback([&]() {
            order.push_back(1);
            service.RemoveBeforeHistoryCallback(second);
            if (late == 0) {
                late = service.AddBeforeHistoryCallback([&]() { order.push_back(3); });
            }
        });
        second                            = service.AddBeforeHistoryCallback([&]() { order.push_back(2); });
        EXPECT_FALSE(service.Undo());
        EXPECT_EQ(order, (std::vector<int>{1}));
        EXPECT_FALSE(service.Redo());
        EXPECT_EQ(order, (std::vector<int>{1, 1, 3}));
        service.RemoveBeforeHistoryCallback(first);
        service.RemoveBeforeHistoryCallback(late);
    }

    TEST(CommandServiceTest, HistoryIsRecheckedAfterPreparationChangesIt)
    {
        CommandService service;
        int            value = 0;
        service.Execute(std::make_unique<AddCommand>(value, 3));
        service.AddBeforeHistoryCallback([&]() { service.Clear(); });
        EXPECT_FALSE(service.Undo());
        EXPECT_EQ(value, 3);
        EXPECT_EQ(service.GetUndoCount(), 0u);
        EXPECT_EQ(service.GetRedoCount(), 0u);
    }

    TEST(CommandServiceTest, ClearDuringExecuteKeepsOnlyCommandsFromTheNewSession)
    {
        CommandService service;
        int            oldValue = 0;
        int            newValue = 0;
        service.Execute(std::make_unique<CallbackCommand>(
            [&]() {
                ++oldValue;
                service.Clear();
                service.Execute(std::make_unique<AddCommand>(newValue, 2));
            },
            [&]() { --oldValue; }));
        EXPECT_EQ(service.GetUndoCount(), 1u);
        EXPECT_EQ(service.GetRedoCount(), 0u);
        EXPECT_TRUE(service.Undo());
        EXPECT_EQ(newValue, 0);
        EXPECT_EQ(oldValue, 1);
    }

    TEST(CommandServiceTest, ClearDuringUndoOrRedoDoesNotReinsertAnOldSessionCommand)
    {
        for (bool clearOnUndo : {false, true}) {
            CommandService service;
            int            value     = 0;
            bool           clearOnDo = false;
            service.Execute(std::make_unique<CallbackCommand>(
                [&]() {
                    ++value;
                    if (clearOnDo) {
                        service.Clear();
                    }
                },
                [&]() {
                    --value;
                    if (clearOnUndo) {
                        service.Clear();
                    }
                }));
            EXPECT_TRUE(service.Undo());
            EXPECT_EQ(value, 0);
            if (!clearOnUndo) {
                ASSERT_EQ(service.GetRedoCount(), 1u);
                clearOnDo = true;
                EXPECT_TRUE(service.Redo());
                EXPECT_EQ(value, 1);
            }
            EXPECT_EQ(service.GetUndoCount(), 0u);
            EXPECT_EQ(service.GetRedoCount(), 0u);
        }
    }

    TEST(CommandServiceTest, FailedTransactionRedoRestoresEarlierCommandsAndKeepsHistory)
    {
        class FallibleAdd final : public UndoCommand {
        public:
            FallibleAdd(int &value, bool &allowed) : value(value), allowed(allowed)
            {
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                value -= 10;
            }
            bool TryDo() override
            {
                if (!allowed)
                    return false;
                value += 10;
                return true;
            }

        private:
            int  &value;
            bool &allowed;
        };
        CommandService service;
        int            value   = 0;
        bool           allowed = true;
        service.BeginTransaction("fallible group");
        ASSERT_TRUE(service.Execute(std::make_unique<AddCommand>(value, 1)));
        ASSERT_TRUE(service.Execute(std::make_unique<FallibleAdd>(value, allowed)));
        service.EndTransaction();
        EXPECT_EQ(value, 11);
        ASSERT_TRUE(service.Undo());
        allowed = false;
        EXPECT_FALSE(service.Redo());
        EXPECT_EQ(value, 0);
        EXPECT_FALSE(service.CanUndo());
        EXPECT_TRUE(service.CanRedo());
        allowed = true;
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(value, 11);
    }

    TEST(CommandServiceTest, RequestedHistoryDefersWithoutChangingSynchronousExecution)
    {
        CommandService    service;
        int               value = 0;
        std::vector<bool> requests;
        service.SetHistoryDispatcher([&](bool redo) {
            requests.push_back(redo);
            return true;
        });
        ASSERT_TRUE(service.Execute(std::make_unique<AddCommand>(value, 5)));
        EXPECT_EQ(value, 5);
        const auto revision = service.GetRevision();
        ASSERT_TRUE(service.RequestUndo());
        EXPECT_EQ(value, 5);
        EXPECT_EQ(service.GetRevision(), revision);
        ASSERT_EQ(requests, std::vector<bool>{false});
        ASSERT_TRUE(service.Undo());
        EXPECT_EQ(value, 0);
        ASSERT_TRUE(service.RequestRedo());
        EXPECT_EQ(value, 0);
        EXPECT_EQ(requests, (std::vector<bool>{false, true}));
        service.SetHistoryDispatcher({});
        ASSERT_TRUE(service.RequestRedo());
        EXPECT_EQ(value, 5);
    }

    TEST(CommandServiceTest, BoundedHistoryReleasesOldestEditsAndContinuesAfterLimit)
    {
        CommandService service;
        int            value = 0;
        service.SetHistoryLimit(31);
        for (int i = 0; i != 70; ++i)
            ASSERT_TRUE(service.Execute(std::make_unique<AddCommand>(value, 1)));
        EXPECT_EQ(value, 70);
        EXPECT_EQ(service.GetUndoCount(), 31u);
        while (service.CanUndo())
            ASSERT_TRUE(service.Undo());
        EXPECT_EQ(value, 39);
        EXPECT_EQ(service.GetRedoCount(), 31u);
        service.SetHistoryLimit(2);
        EXPECT_EQ(service.GetRedoCount(), 2u);
        ASSERT_TRUE(service.Redo());
        ASSERT_TRUE(service.Redo());
        EXPECT_EQ(value, 41);
        ASSERT_TRUE(service.Execute(std::make_unique<AddCommand>(value, 1)));
        EXPECT_EQ(service.GetUndoCount(), 2u);
        service.Clear();
        service.SetHistoryLimit(0);
        for (int i = 0; i != 40; ++i)
            ASSERT_TRUE(service.Execute(std::make_unique<AddCommand>(value, 1)));
        EXPECT_EQ(service.GetUndoCount(), 40u);
    }

    TEST(CommandServiceTest, RequestExecuteSeparatesQueuedCompletionFromSynchronousResult)
    {
        class ModeAdd final : public AddCommand {
        public:
            ModeAdd(int &value, CommandExecutionMode mode) : AddCommand(value, 5), mode(mode)
            {
            }
            CommandExecutionMode GetExecutionMode() const override
            {
                return mode;
            }
            CommandExecutionMode mode;
        };
        CommandService                     service;
        int                                value = 0;
        std::vector<CommandCompletion>     results;
        const auto                         done = [&](CommandCompletion result) { results.push_back(result); };
        UndoCommandPtr                     pending;
        CommandService::CompletionCallback completion;
        service.SetExecutionDispatcher([&](UndoCommandPtr command, CommandService::CompletionCallback callback) {
            pending    = std::move(command);
            completion = std::move(callback);
            return true;
        });
        const auto before = service.GetRevision();
        EXPECT_EQ(service.RequestExecute(std::make_unique<ModeAdd>(value, CommandExecutionMode::HOST_SAFE_TICK), done), CommandSubmission::QUEUED);
        EXPECT_EQ(value, 0);
        EXPECT_EQ(service.GetRevision(), before);
        EXPECT_EQ(service.GetUndoCount(), 0u);
        EXPECT_TRUE(results.empty());
        ASSERT_TRUE(service.Execute(std::move(pending)));
        completion(CommandCompletion::SUCCEEDED);
        EXPECT_EQ(value, 5);
        EXPECT_EQ(results, (std::vector<CommandCompletion>{CommandCompletion::SUCCEEDED}));
        EXPECT_EQ(service.RequestExecute(std::make_unique<ModeAdd>(value, CommandExecutionMode::IMMEDIATE), done), CommandSubmission::EXECUTED);
        EXPECT_EQ(value, 10);
        EXPECT_EQ(service.GetUndoCount(), 2u);
        service.SetExecutionDispatcher({});
        EXPECT_EQ(service.RequestExecute(std::make_unique<ModeAdd>(value, CommandExecutionMode::HOST_SAFE_TICK), done), CommandSubmission::REJECTED);
        EXPECT_EQ(value, 10);
        EXPECT_EQ(results.back(), CommandCompletion::FAILED);
        EXPECT_EQ(results.size(), 3u);
        ASSERT_TRUE(service.Execute(std::make_unique<ModeAdd>(value, CommandExecutionMode::HOST_SAFE_TICK)));
        EXPECT_EQ(value, 15);
    }

    TEST(CommandServiceTest, UnknownExecutionModesAndDeferredTransactionsAreRejected)
    {
        class ClassifiedCommand final : public UndoCommand {
        public:
            ClassifiedCommand(CommandExecutionMode mode, int &applied) : mode(mode), applied(applied)
            {
            }
            void Do() override
            {
                ++applied;
            }
            void Undo() override
            {
                --applied;
            }
            CommandExecutionMode GetExecutionMode() const override
            {
                return mode;
            }
            CommandExecutionMode mode;
            int                 &applied;
        };
        CommandService service;
        int            applied = 0, dispatched = 0, failed = 0;
        service.SetExecutionDispatcher([&](UndoCommandPtr, CommandService::CompletionCallback) {
            ++dispatched;
            return false;
        });
        const auto callback = [&](CommandCompletion result) {
            EXPECT_EQ(result, CommandCompletion::FAILED);
            ++failed;
        };
        for (const auto mode : {CommandExecutionMode::END, static_cast<CommandExecutionMode>(99)})
            EXPECT_EQ(service.RequestExecute(std::make_unique<ClassifiedCommand>(mode, applied), callback), CommandSubmission::REJECTED);
        service.BeginTransaction();
        EXPECT_EQ(service.RequestExecute(std::make_unique<ClassifiedCommand>(CommandExecutionMode::HOST_SAFE_TICK, applied), callback),
                  CommandSubmission::REJECTED);
        service.EndTransaction();
        EXPECT_EQ(applied, 0);
        EXPECT_EQ(dispatched, 0);
        EXPECT_EQ(failed, 3);
        EXPECT_EQ(service.GetUndoCount(), 0u);
    }

} // namespace sky::editor
